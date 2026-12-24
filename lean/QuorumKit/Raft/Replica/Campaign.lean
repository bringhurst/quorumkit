import QuorumKit.Raft.Replica.State

/-!
# Does this reply count?

A has its own vote in term 8. A yes from B would give A two of three.
What if the reply is for term 7? Trace `requestTerm` in `receiveVoteReply`.
A duplicate reply also needs care. `recordGrant` counts a peer once.

See the [Raft paper](https://raft.github.io/raft.pdf), §5.2. For pre-votes
see [Ongaro's thesis](https://web.stanford.edu/~ouster/cgi-bin/papers/OngaroPhD.pdf),
§9.6. Two pre-vote attempts can ask about the same future term. We use a
round number to tell their replies apart.
-/

namespace QuorumKit.Raft

private def validVoters (voters : List UInt64) : Bool :=
  decide (voters ≠ [] ∧ voters.Nodup)

def validConfiguration : Configuration → Bool
  | .stable voters => validVoters voters
  | .joint oldVoters newVoters => validVoters oldVoters && validVoters newVoters

private def campaignRole (configuration : Configuration) (campaign : Campaign) : Role :=
  if won : elected configuration campaign = true then
    .leader configuration campaign won
  else
    .candidate configuration campaign

private theorem campaignRole_waits (configuration : Configuration) (campaign : Campaign) :
    ∀ voters pending, campaignRole configuration campaign = .candidate voters pending →
      elected voters pending ≠ true := by
  intro voters pending role
  unfold campaignRole at role
  split at role
  · contradiction
  · obtain ⟨rfl, rfl⟩ := Role.candidate.inj role
    assumption

/-- Start a campaign after the host's election timeout and pre-vote checks.
The host writes the new hard state before sending requests or acting as leader. -/
def beginCampaign (state : ReplicaState) (configuration : Configuration) (self maxTerm : UInt64) :
    Option ReplicaState :=
  match state.role with
  | .leader .. => none
  | _ =>
    if validConfiguration configuration then
      (startElection state.hard configuration self maxTerm).map fun (hard, campaign) =>
        { hard, role := campaignRole configuration campaign }
    else
      none

def observeTerm (state : ReplicaState) (term : UInt64) : ReplicaState :=
  if state.hard.term < term then
    { hard := { state.hard with term, votedFor := none }, role := .follower }
  else
    state

theorem observeTerm_monotone (state : ReplicaState) (term : UInt64) :
    state.hard.term ≤ (observeTerm state term).hard.term := by
  by_cases later : state.hard.term < term
  · simpa [observeTerm, later] using UInt64.le_of_lt later
  · simp [observeTerm, later]

/-- Count only replies for the active campaign from its voters. A higher term
in such a reply ends the campaign and clears the vote. -/
def receiveVoteReply (state : ReplicaState) (reply : VoteReply) : ReplicaState :=
  match state.role with
  | .candidate configuration campaign =>
    -- Match the reply to this campaign first. Only a reply from one of its voters can end
    -- it here.
    if reply.requestTerm = campaign.term ∧ isVoter configuration reply.peer = true then
      if state.hard.term < reply.term then
        observeTerm state reply.term
      else
        { state with role := campaignRole configuration (recordGrant configuration campaign reply) }
    else
      state
  | _ => state

theorem receiveVoteReply_candidate_waits {state : ReplicaState} {reply : VoteReply} {voters : Configuration}
    {prior : Campaign} (active : state.role = .candidate voters prior) (waiting : elected voters prior ≠ true)
    {nextVoters : Configuration} {next : Campaign}
    (role : (receiveVoteReply state reply).role = .candidate nextVoters next) : elected nextVoters next ≠ true := by
  simp only [receiveVoteReply, active] at role
  split at role
  · split at role
    · rename_i higher
      simp [observeTerm, higher] at role
    · exact campaignRole_waits _ _ _ _ role
  · obtain ⟨rfl, rfl⟩ := Role.candidate.inj (active.symm.trans role)
    exact waiting

/-- A candidate without a quorum can win only by adding the reply's
vote in its own term. -/
theorem receiveVoteReply_winning_vote {state : ReplicaState} {reply : VoteReply} {configuration newVoters : Configuration}
    {campaign electedCampaign : Campaign} {quorum : elected newVoters electedCampaign = true}
    (active : state.role = .candidate configuration campaign) (waiting : elected configuration campaign ≠ true)
    (won : (receiveVoteReply state reply).role = .leader newVoters electedCampaign quorum) :
    reply.term = electedCampaign.term ∧ reply.peer ∈ electedCampaign.votes := by
  simp only [receiveVoteReply, active] at won
  split at won
  · split at won
    · rename_i higher
      simp [observeTerm, higher] at won
    · unfold campaignRole at won
      split at won
      · rename_i successful
        obtain ⟨_, same⟩ := Role.leader.inj won
        subst electedCampaign
        unfold recordGrant at successful ⊢
        split at successful <;> rename_i accepted
        · rw [ite_eq_left accepted]
          exact ⟨accepted.2.1, List.mem_cons_self⟩
        · exact (waiting successful).elim
      · contradiction
  · simp [active] at won

/-- A vote reply can end a campaign without changing the log tip. -/
theorem receiveVoteReply_keeps_log_tip (state : ReplicaState) (reply : VoteReply) :
    (receiveVoteReply state reply).hard.lastLogIndex = state.hard.lastLogIndex ∧
      (receiveVoteReply state reply).hard.lastLogTerm = state.hard.lastLogTerm := by
  cases role : state.role with
  | follower | leader _ _ _ => simp [receiveVoteReply, role]
  | candidate _ _ =>
    simp only [receiveVoteReply, role]
    split
    · split
      · rename_i higher
        simp [observeTerm, higher]
      · simp
    · simp

/-- The campaign and the configuration used when it started. A later
membership entry can change the leader's active voters. -/
def Role.ballot : Role → Option (Configuration × Campaign)
  | .follower => none
  | .candidate configuration campaign | .leader configuration campaign _ => some (configuration, campaign)

/-- Beginning a campaign chooses its ballot and first vote. The host
can use the ballot after syncing the returned hard state. -/
theorem beginCampaign_ballot {state next : ReplicaState} {configuration : Configuration} {self limit : UInt64}
    (started : beginCampaign state configuration self limit = some next) :
    ∃ campaign, next.role.ballot = some (configuration, campaign) ∧ campaign.candidate = self ∧
      campaign.votes = [self] ∧ campaign.term = next.hard.term ∧ next.hard.votedFor = some self := by
  have project (computed : (startElection state.hard configuration self limit).map
      (fun (hard, campaign) => { hard, role := campaignRole configuration campaign }) = some next) :
      ∃ campaign, next.role.ballot = some (configuration, campaign) ∧ campaign.candidate = self ∧
        campaign.votes = [self] ∧ campaign.term = next.hard.term ∧ next.hard.votedFor = some self := by
    cases election : startElection state.hard configuration self limit with
    | none => simp [election] at computed
    | some result =>
      obtain ⟨hard, campaign⟩ := result
      simp only [election, Option.map_some, Option.some.injEq] at computed
      subst next
      obtain ⟨candidate, votes⟩ := startElection_self_vote _ _ _ _ _ _ election
      obtain ⟨_, _, term, vote⟩ := startElection_raises_term _ _ _ _ _ _ election
      refine ⟨campaign, ?_, candidate, votes, term, vote⟩
      unfold campaignRole
      split <;> rfl
  unfold beginCampaign at started
  split at started
  · contradiction
  · split at started
    · exact project started
    · contradiction

theorem beginCampaign_candidate_waits {state next : ReplicaState} {configuration : Configuration} {self limit : UInt64}
    (started : beginCampaign state configuration self limit = some next)
    {voters : Configuration} {campaign : Campaign} (role : next.role = .candidate voters campaign) :
    elected voters campaign ≠ true := by
  unfold beginCampaign at started
  split at started
  · contradiction
  · split at started
    · obtain ⟨⟨hard, ballot⟩, _, rfl⟩ := Option.map_eq_some_iff.mp started
      exact campaignRole_waits configuration ballot voters campaign role
    · contradiction

/-- A reply can leave the old ballot, end it, or count one vote for it.
This view keeps the starting voter list even when the reply elects the
leader. -/
theorem receiveVoteReply_ballot (state : ReplicaState) (reply : VoteReply) :
    (receiveVoteReply state reply).role.ballot = state.role.ballot ∨
      (receiveVoteReply state reply).role.ballot = none ∨
      ∃ configuration campaign, state.role = .candidate configuration campaign ∧
        (receiveVoteReply state reply).role.ballot = some (configuration, recordGrant configuration campaign reply) := by
  cases role : state.role with
  | follower => simp [receiveVoteReply, role]
  | leader configuration campaign won => simp [receiveVoteReply, role]
  | candidate configuration campaign =>
    simp only [receiveVoteReply, role]
    by_cases paired : reply.requestTerm = campaign.term ∧ isVoter configuration reply.peer = true
    · rw [ite_eq_left paired]
      by_cases higher : state.hard.term < reply.term
      · exact Or.inr (Or.inl (by simp [observeTerm, higher, Role.ballot]))
      · refine Or.inr (Or.inr ⟨configuration, campaign, rfl, ?_⟩)
        simp only [higher, ite_false, campaignRole]
        split <;> rfl
    · exact Or.inl (by simp [paired, role])

/-- Counting a reply keeps the configuration and term of the ballot. -/
theorem receiveVoteReply_ballot_round {state : ReplicaState} {reply : VoteReply} {configuration campaign}
    (active : (receiveVoteReply state reply).role.ballot = some (configuration, campaign)) :
    ∃ prior, state.role.ballot = some (configuration, prior) ∧ campaign.term = prior.term := by
  rcases receiveVoteReply_ballot state reply with kept | gone | ⟨voters, prior, role, counted⟩
  · exact ⟨campaign, kept.symm.trans active, rfl⟩
  · rw [gone] at active
    contradiction
  · obtain ⟨rfl, rfl⟩ := Prod.mk.inj (Option.some.inj (active.symm.trans counted))
    exact ⟨prior, by simp [role, Role.ballot], (recordGrant_keeps_candidate_term _ _ _).2⟩

theorem receiveVoteReply_hard_with_ballot {state : ReplicaState} {reply : VoteReply} {configuration campaign}
    (active : (receiveVoteReply state reply).role.ballot = some (configuration, campaign)) :
    (receiveVoteReply state reply).hard = state.hard := by
  cases role : state.role with
  | follower | leader _ _ _ => simp [receiveVoteReply, role]
  | candidate voters prior =>
    by_cases paired : reply.requestTerm = prior.term ∧ isVoter voters reply.peer = true
    · by_cases higher : state.hard.term < reply.term
      · simp [receiveVoteReply, role, paired, observeTerm, higher, Role.ballot] at active
      · simp [receiveVoteReply, role, paired, higher]
    · simp [receiveVoteReply, role, paired]

/-- A reply either ends the ballot or keeps its term in sync with the
hard state. Counting a vote cannot put the ballot in another term. -/
theorem receiveVoteReply_ballot_term {state : ReplicaState} {reply : VoteReply} {configuration campaign}
    (before : ∀ voters prior, state.role.ballot = some (voters, prior) → prior.term = state.hard.term)
    (active : (receiveVoteReply state reply).role.ballot = some (configuration, campaign)) :
    campaign.term = (receiveVoteReply state reply).hard.term := by
  rw [receiveVoteReply_hard_with_ballot active]
  rcases receiveVoteReply_ballot state reply with same | gone | ⟨voters, prior, candidate, counted⟩
  · exact before configuration campaign (same.symm.trans active)
  · rw [gone] at active
    contradiction
  · obtain ⟨_, rfl⟩ := Prod.mk.inj (Option.some.inj (active.symm.trans counted))
    exact (recordGrant_keeps_candidate_term _ _ _).2.trans (before voters prior (by simp [candidate, Role.ballot]))

theorem receiveVoteReply_term_monotone (state : ReplicaState) (reply : VoteReply) :
    state.hard.term ≤ (receiveVoteReply state reply).hard.term := by
  cases role : state.role with
  | follower => simp [receiveVoteReply, role]
  | leader _ _ _ => simp [receiveVoteReply, role]
  | candidate configuration campaign =>
    by_cases active : reply.requestTerm = campaign.term ∧ isVoter configuration reply.peer = true
    · by_cases later : state.hard.term < reply.term
      · simpa [receiveVoteReply, role, active, later] using observeTerm_monotone state reply.term
      · simp [receiveVoteReply, role, active, later]
    · simp [receiveVoteReply, role, active]

/-! ## Ask about the next term before writing a vote -/

/-- Start a pre-vote round. A quorum of one can enter the election at once.
A larger quorum needs remote grants before the term and vote change. -/
def beginPreCampaign (state : ReplicaState) (configuration : Configuration) (self maxTerm round : UInt64) :
    Option ReplicaState := do
  let next ← beginCampaign state configuration self maxTerm
  match next.role with
  | .candidate _ campaign =>
    some { state with role := .follower, preCampaign := some { configuration, campaign, round } }
  | _ => some next

/-- The reply's term is the voter's current term. Count a grant in the
prospective term after checking that the reply belongs to this round and
the voter is not ahead of us. See Ongaro's thesis, §9.6 for pre-vote. -/
def receivePreVoteReply (state : ReplicaState) (round : UInt64) (reply : VoteReply) : ReplicaState :=
  match state.preCampaign with
  | none => state
  | some pending =>
    -- A can time out twice while still asking about term 8. The round identifies which
    -- question B answered.
    if round = pending.round ∧ reply.requestTerm = pending.campaign.term ∧
        isVoter pending.configuration reply.peer = true then
      if state.hard.term < reply.term then
        observeTerm state reply.term
      else
        let campaign := recordGrant pending.configuration pending.campaign { reply with term := pending.campaign.term }
        if elected pending.configuration campaign then
          (beginCampaign state pending.configuration campaign.candidate campaign.term).getD state
        else
          { state with preCampaign := some { pending with campaign } }
    else
      state

theorem stalePreVoteRound_unchanged (state : ReplicaState) (pending : PreCampaign) (round : UInt64)
    (reply : VoteReply) (active : state.preCampaign = some pending) (stale : round ≠ pending.round) :
    receivePreVoteReply state round reply = state := by
  simp [receivePreVoteReply, active, stale]

theorem preVoteWithoutQuorum_preserves_hard (state : ReplicaState) (pending : PreCampaign) (round : UInt64)
    (reply : VoteReply) (active : state.preCampaign = some pending) (current : reply.term ≤ state.hard.term)
    (notWon : elected pending.configuration
      (recordGrant pending.configuration pending.campaign { reply with term := pending.campaign.term }) = false) :
    (receivePreVoteReply state round reply).hard = state.hard := by
  simp only [receivePreVoteReply, active, UInt64.not_lt.mpr current, ite_false, notWon, Bool.false_eq_true]
  split <;> rfl

end QuorumKit.Raft
