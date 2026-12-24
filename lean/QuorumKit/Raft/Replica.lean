import QuorumKit.Raft.Commit
import QuorumKit.Raft.Election
import QuorumKit.Raft.Follower
import QuorumKit.Raft.Membership

/-!
# Replica transitions

Join voting, log replication, and membership in one local state. A leader
carries the quorum that elected it. Its active voter list can then change
as it appends configuration entries.
-/

namespace QuorumKit.Raft

inductive Role where
  | follower
  | candidate (configuration : Configuration) (campaign : Campaign)
  | leader (configuration : Configuration) (campaign : Campaign) (quorum : elected configuration campaign = true)

structure PreCampaign where
  configuration : Configuration
  campaign : Campaign
  round : UInt64

structure ReplicaState where
  hard : State
  role : Role
  preCampaign : Option PreCampaign := none
  leaderMembership : Option Membership := none

/-! ## Elections and messages -/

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

def receiveVote (state : ReplicaState) (request : VoteRequest) : ReplicaState × Bool :=
  let (hard, granted) := step state.hard request
  let updated := if state.hard.term < hard.term then { hard, role := .follower } else { state with hard }
  (updated, granted)

def receiveAppend (state : ReplicaState) (term : UInt64) (log : LogView UInt64)
    (request : AppendRequest UInt64) : ReplicaState × Option AppendEdit :=
  let (hard, edit) := stepAppend state.hard term log request
  let updated := if term < state.hard.term then state else { hard, role := .follower }
  (updated, edit)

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

/-! ## Local log writes -/

/-- Assign the next log position in the leader's term. The host must finish
writing this entry before using the new position in a replication request. -/
def appendLocal (state : ReplicaState) (maxIndex : UInt64) : Option ReplicaState :=
  match state.role with
  | .leader .. =>
    if state.hard.lastLogIndex < maxIndex then
      let hard := { state.hard with
        lastLogIndex := state.hard.lastLogIndex + 1
        lastLogTerm := state.hard.term }
      some { state with hard }
    else
      none
  | _ => none

theorem appendLocal_extends (state next : ReplicaState) (maxIndex : UInt64)
    (appended : appendLocal state maxIndex = some next) :
    next.hard.lastLogIndex.toNat = state.hard.lastLogIndex.toNat + 1 ∧
      next.hard.lastLogTerm = state.hard.term ∧ next.hard.term = state.hard.term ∧
      next.hard.votedFor = state.hard.votedFor ∧ next.role = state.role := by
  cases role : state.role with
  | follower => simp [appendLocal, role] at appended
  | candidate _ _ => simp [appendLocal, role] at appended
  | leader _ _ _ =>
    by_cases fits : state.hard.lastLogIndex < maxIndex
    · simp only [appendLocal, role, ite_eq_left fits, Option.some.injEq] at appended
      subst next
      refine ⟨?_, rfl, rfl, rfl, rfl⟩

      -- The index limit keeps the fixed-width addition from wrapping.
      rw [UInt64.toNat_add]
      apply Nat.mod_eq_of_lt
      have below := UInt64.lt_iff_toNat_lt.mp fits
      have limit := maxIndex.toNat_lt
      change state.hard.lastLogIndex.toNat + 1 < 2 ^ 64
      omega
    · simp [appendLocal, role, fits] at appended

/-! ## Membership and commit -/

/-- Use the election's configuration until the leader writes a newer one. -/
def activeMembership (state : ReplicaState) : Option Membership :=
  match state.role with
  | .leader configuration .. => some (state.leaderMembership.getD { index := 0, configuration })
  | _ => none

/-- Only a stable leader can start a change. Each added voter must have a
confirmed match at or beyond the chosen position in the leader's log.
See Ongaro's thesis, §4.2.1. -/
def membershipCaughtUpThrough (state : ReplicaState) (barrier : UInt64) (newVoters : List UInt64)
    (matchIndex : UInt64 → Option Nat) : Bool :=
  if barrier ≤ state.hard.lastLogIndex then
    match (activeMembership state).map Membership.configuration with
    | some (.stable voters) => votersCaughtUp voters newVoters barrier.toNat matchIndex
    | _ => false
  else
    false

theorem membershipCaughtUpThrough_has_match (state : ReplicaState) (barrier : UInt64)
    (current : Membership) (oldVoters newVoters : List UInt64) (matchIndex : UInt64 → Option Nat)
    (active : activeMembership state = some current) (stable : current.configuration = .stable oldVoters)
    (ready : membershipCaughtUpThrough state barrier newVoters matchIndex = true)
    (voter : UInt64) (new : voter ∈ newVoters) (added : voter ∉ oldVoters) :
    ∃ index, matchIndex voter = some index ∧ barrier.toNat ≤ index := by
  by_cases fits : barrier ≤ state.hard.lastLogIndex
  · have caughtUp : votersCaughtUp oldVoters newVoters barrier.toNat matchIndex = true := by
      simpa [membershipCaughtUpThrough, fits, active, stable] using ready
    exact votersCaughtUp_has_match _ _ _ _ caughtUp voter new added
  · simp [membershipCaughtUpThrough, fits] at ready

/-- By default, learners must reach the current log tip. -/
def membershipCaughtUp (state : ReplicaState) (newVoters : List UInt64)
    (matchIndex : UInt64 → Option Nat) : Bool :=
  membershipCaughtUpThrough state state.hard.lastLogIndex newVoters matchIndex

theorem membershipCaughtUp_has_match (state : ReplicaState) (current : Membership)
    (oldVoters newVoters : List UInt64) (matchIndex : UInt64 → Option Nat)
    (active : activeMembership state = some current) (stable : current.configuration = .stable oldVoters)
    (ready : membershipCaughtUp state newVoters matchIndex = true)
    (voter : UInt64) (new : voter ∈ newVoters) (added : voter ∉ oldVoters) :
    ∃ index, matchIndex voter = some index ∧ state.hard.lastLogIndex.toNat ≤ index := by
  exact membershipCaughtUpThrough_has_match _ _ _ _ _ _ active stable ready voter new added

/-- Change the quorum for a configuration entry and the entries that follow
it. Drain the old quorum's pending entries first. The configuration record
must be durable before using the new position or quorum. -/
def appendMembership (state : ReplicaState) (committed maxIndex : UInt64) (change : MembershipChange) :
    Option ReplicaState :=
  if committed = state.hard.lastLogIndex then do
    let current ← activeMembership state
    let next ← appendLocal state maxIndex
    let membership ← planMembership current committed.toNat next.hard.lastLogIndex.toNat change
    some { next with leaderMembership := some membership }
  else
    none

theorem appendMembership_drains_log (state next : ReplicaState) (committed maxIndex : UInt64)
    (change : MembershipChange) (appended : appendMembership state committed maxIndex change = some next) :
    committed = state.hard.lastLogIndex := by
  by_cases ready : committed = state.hard.lastLogIndex
  · exact ready
  · simp [appendMembership, ready] at appended

private theorem activeMembership_afterLocal (state entry : ReplicaState) (maxIndex : UInt64)
    (current updated : Membership) (before : activeMembership state = some current)
    (assigned : appendLocal state maxIndex = some entry) :
    activeMembership { entry with leaderMembership := some updated } = some updated := by
  obtain ⟨_, _, _, _, sameRole⟩ := appendLocal_extends state entry maxIndex assigned
  cases role : state.role with
  | follower => simp [activeMembership, role] at before
  | candidate _ _ => simp [activeMembership, role] at before
  | leader _ _ _ =>
    rw [role] at sameRole
    simp [activeMembership, sameRole]

/-- A successful append uses the planned configuration at the next log
position. The disk record must carry those voters at that position. -/
theorem appendMembership_has_plan (state next : ReplicaState) (committed maxIndex : UInt64)
    (change : MembershipChange) (appended : appendMembership state committed maxIndex change = some next) :
    ∃ current updated, activeMembership state = some current ∧ activeMembership next = some updated ∧
      updated.index = state.hard.lastLogIndex.toNat + 1 ∧
      planMembership current committed.toNat updated.index change = some updated := by
  have ready := appendMembership_drains_log state next committed maxIndex change appended
  rw [appendMembership, ite_eq_left ready] at appended
  cases before : activeMembership state with
  | none => simp [before] at appended
  | some current =>
    cases assigned : appendLocal state maxIndex with
    | none => simp [before, assigned] at appended
    | some entry =>
      cases planned : planMembership current committed.toNat entry.hard.lastLogIndex.toNat change with
      | none => simp [before, assigned, planned] at appended
      | some updated =>
        simp [before, assigned, planned] at appended
        subst next

        have index := planMembership_index planned
        exact ⟨current, updated, rfl, activeMembership_afterLocal state entry maxIndex current updated before assigned,
          index.trans (appendLocal_extends state entry maxIndex assigned).1, by simpa only [index] using planned⟩

/-- A membership record extends the log exactly once in the leader's term. -/
theorem appendMembership_extends_log {state next : ReplicaState} {committed maxIndex : UInt64}
    {change : MembershipChange} (appended : appendMembership state committed maxIndex change = some next) :
    next.hard.lastLogIndex.toNat = state.hard.lastLogIndex.toNat + 1 ∧
      next.hard.lastLogTerm = state.hard.term ∧ next.hard.term = state.hard.term ∧
      next.hard.votedFor = state.hard.votedFor := by
  have ready := appendMembership_drains_log state next committed maxIndex change appended
  rw [appendMembership, ite_eq_left ready] at appended
  cases before : activeMembership state with
  | none => simp [before] at appended
  | some current =>
    cases assigned : appendLocal state maxIndex with
    | none => simp [before, assigned] at appended
    | some entry =>
      cases planned : planMembership current committed.toNat entry.hard.lastLogIndex.toNat change with
      | none => simp [before, assigned, planned] at appended
      | some updated =>
        simp [before, assigned, planned] at appended
        subst next
        obtain ⟨index, tip, term, vote, _⟩ := appendLocal_extends state entry maxIndex assigned
        exact ⟨index, tip, term, vote⟩

theorem appendMembership_preserves_vote {state next : ReplicaState} {committed maxIndex : UInt64}
    {change : MembershipChange} (appended : appendMembership state committed maxIndex change = some next) :
    next.hard.term = state.hard.term ∧ next.hard.votedFor = state.hard.votedFor :=
  (appendMembership_extends_log appended).2.2

theorem appendMembership_shares_side (state next : ReplicaState) (committed maxIndex : UInt64)
    (change : MembershipChange) (current updated : Membership)
    (appended : appendMembership state committed maxIndex change = some next)
    (before : activeMembership state = some current) (after : activeMembership next = some updated) :
    ∃ voters, current.configuration.HasSide voters ∧ updated.configuration.HasSide voters := by
  obtain ⟨old, new, source, target, _, planned⟩ := appendMembership_has_plan state next committed maxIndex change appended
  cases Option.some.inj (before.symm.trans source)
  cases Option.some.inj (after.symm.trans target)
  exact planMembership_shares_side _ _ _ _ _ planned

theorem appendMembership_quorums_intersect (state next : ReplicaState) (committed maxIndex : UInt64)
    (change : MembershipChange) (current updated : Membership)
    (appended : appendMembership state committed maxIndex change = some next)
    (before : activeMembership state = some current) (after : activeMembership next = some updated)
    (oldVotes newVotes : UInt64 → Bool) (old : hasQuorum current.configuration oldVotes = true)
    (new : hasQuorum updated.configuration newVotes = true) :
    ∃ voter, oldVotes voter = true ∧ newVotes voter = true := by
  obtain ⟨voters, oldSide, newSide⟩ := appendMembership_shares_side state next committed maxIndex
    change current updated appended before after
  obtain ⟨voter, _, votes⟩ := quorums_intersect_on _ _ voters oldVotes newVotes oldSide newSide old new
  exact ⟨voter, votes⟩

/-- A campaign on either side of one membership append uses a quorum
that overlaps the other side. If both campaigns won in the same term,
the shared vote record identifies the same candidate. -/
theorem elected_same_candidate_after_membership_append (state next : ReplicaState)
    (committed maxIndex : UInt64) (change : MembershipChange) (current updated : Membership)
    (appended : appendMembership state committed maxIndex change = some next)
    (before : activeMembership state = some current) (after : activeMembership next = some updated)
    (first second : Campaign) (voteAt : UInt64 → UInt64 → Option UInt64)
    (sameTerm : first.term = second.term)
    (firstRecorded : ∀ voter, first.votes.contains voter → voteAt voter first.term = some first.candidate)
    (secondRecorded : ∀ voter, second.votes.contains voter → voteAt voter second.term = some second.candidate)
    (firstWon : elected current.configuration first = true)
    (secondWon : elected updated.configuration second = true) :
    first.candidate = second.candidate := by
  obtain ⟨voter, firstVote, secondVote⟩ := appendMembership_quorums_intersect state next committed maxIndex
    change current updated appended before after (first.votes.contains ·) (second.votes.contains ·)
    firstWon secondWon
  exact same_candidate_of_recorded_grants first second voteAt voter sameTerm
    (firstRecorded voter firstVote) (secondRecorded voter secondVote)

/-- A leader removed by a final configuration steps down after that record
commits. Until then it can replicate the record to the new voters.
See Ongaro's thesis, §4.2.2. -/
def membershipCommitted (state : ReplicaState) (committed : Nat) : ReplicaState :=
  match state.role, state.leaderMembership with
  | .leader _ campaign _, some membership =>
    if membership.index ≤ committed ∧ isVoter membership.configuration campaign.candidate = false then
      { hard := state.hard, role := .follower }
    else
      state
  | _, _ => state

/-- The host passes only durable matches. Use the campaign configuration
until the leader appends a membership record. -/
def commitAsLeader (state : ReplicaState) (matchIndex : UInt64 → Nat) (committed : Nat)
    (entries : List (Nat × UInt64)) : Nat :=
  match activeMembership state with
  | some membership => leaderCommit membership.configuration matchIndex state.hard.term committed entries
  | none => committed

/-- Query the active leader's quorum without changing the replica. The host
chooses which contacts count, including whether to count the leader. -/
def hasLeaderQuorum (state : ReplicaState) (contacts : List UInt64) : Bool :=
  (activeMembership state).any fun membership => hasQuorum membership.configuration contacts.contains

/-- Step down when replies in the leader's contact window do not form a
quorum. See Ongaro's thesis, §6.2. The check grants no lease and does not
change the term or vote. The host tracks contact times. -/
def checkLeaderQuorum (state : ReplicaState) (contacts : List UInt64) : ReplicaState :=
  if (activeMembership state).isNone || hasLeaderQuorum state contacts then state
  else { hard := state.hard, role := .follower }

theorem hasLeaderQuorum_keeps_state (state : ReplicaState) (contacts : List UInt64)
    (quorum : hasLeaderQuorum state contacts = true) : checkLeaderQuorum state contacts = state := by
  simp [checkLeaderQuorum, quorum]

theorem checkLeaderQuorum_preserves_hard (state : ReplicaState) (contacts : List UInt64) :
    (checkLeaderQuorum state contacts).hard = state.hard := by
  unfold checkLeaderQuorum
  split <;> rfl

theorem checkLeaderQuorum_steps_down (state : ReplicaState) (contacts : List UInt64) (membership : Membership)
    (active : activeMembership state = some membership)
    (unreachable : hasQuorum membership.configuration contacts.contains = false) :
    (checkLeaderQuorum state contacts).role = .follower := by
  simp [checkLeaderQuorum, hasLeaderQuorum, active, unreachable]

theorem commitAsLeader_monotone (state : ReplicaState) (matchIndex : UInt64 → Nat) (committed : Nat)
    (entries : List (Nat × UInt64)) : committed ≤ commitAsLeader state matchIndex committed entries := by
  cases active : activeMembership state with
  | none => simp [commitAsLeader, active]
  | some membership =>
    simpa [commitAsLeader, active] using
      leaderCommit_monotone membership.configuration matchIndex state.hard.term committed entries

theorem commitAsLeader_has_certificate (state : ReplicaState) (matchIndex : UInt64 → Nat) (committed : Nat)
    (entries : List (Nat × UInt64)) (advanced : committed < commitAsLeader state matchIndex committed entries) :
    ∃ membership, activeMembership state = some membership ∧
      let index := commitAsLeader state matchIndex committed entries
      (index, state.hard.term) ∈ entries ∧ replicated membership.configuration matchIndex index = true := by
  cases active : activeMembership state with
  | none => simp [commitAsLeader, active] at advanced
  | some membership =>
    rw [commitAsLeader, active] at advanced
    exact ⟨membership, rfl,
      by simpa [commitAsLeader, active] using leaderCommit_has_certificate _ _ _ _ _ advanced⟩

/-- An election on a shared voter side includes a grant from a voter that
matched the commit advance. The match and grant are separate samples. -/
theorem commitAsLeader_intersects_election (state : ReplicaState) (membership : Membership)
    (active : activeMembership state = some membership) (matchIndex : UInt64 → Nat)
    (committed : Nat) (entries : List (Nat × UInt64)) (advanced : committed < commitAsLeader state matchIndex committed entries)
    (configuration : Configuration) (campaign : Campaign) (voters : List UInt64)
    (commitSide : membership.configuration.HasSide voters) (electionSide : configuration.HasSide voters)
    (won : elected configuration campaign = true) :
    ∃ voter ∈ voters, commitAsLeader state matchIndex committed entries ≤ matchIndex voter ∧
      campaign.votes.contains voter = true := by
  obtain ⟨certified, certActive, _, quorum⟩ := commitAsLeader_has_certificate state matchIndex committed entries advanced
  cases Option.some.inj (certActive.symm.trans active)
  obtain ⟨voter, member, matched, vote⟩ := quorums_intersect_on _ _ voters _ _ commitSide electionSide quorum won
  exact ⟨voter, member, of_decide_eq_true matched, vote⟩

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

theorem receiveAppend_follows (state : ReplicaState) (term : UInt64) (log : LogView UInt64)
    (request : AppendRequest UInt64) (current : state.hard.term ≤ term) :
    (receiveAppend state term log request).1.role = .follower := by
  simp [receiveAppend, UInt64.not_lt.mpr current]

end QuorumKit.Raft
