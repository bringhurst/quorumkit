import QuorumKit.Raft.Configuration
import QuorumKit.Raft.Vote

/-!
# Election campaigns

The candidate votes for itself first and counts grants from its voters.
Raft (ATC 2014), §5.2 calls the resulting guarantee Election Safety.
Here the two campaigns use the same configuration and their grants agree
with a shared record of votes for the term.
-/

namespace QuorumKit.Raft

def isVoter (configuration : Configuration) (peer : UInt64) : Bool :=
  match configuration with
  | .stable voters => voters.contains peer
  | .joint oldVoters newVoters => oldVoters.contains peer || newVoters.contains peer

structure Campaign where
  candidate : UInt64
  term : UInt64
  votes : List UInt64

/-- Begin an election with a self vote. The host writes this state before it
sends any vote requests or counts the self vote. -/
def startElection (state : State) (configuration : Configuration) (self maxTerm : UInt64) :
    Option (State × Campaign) :=
  if isVoter configuration self = true ∧ state.term < maxTerm then
    -- The vote for ourselves and the new term go to disk together.
    let term := state.term + 1
    some ({ state with term, votedFor := some self }, { candidate := self, term, votes := [self] })
  else
    none

theorem startElection_raises_term (state next : State) (configuration : Configuration)
    (self maxTerm : UInt64) (campaign : Campaign)
    (started : startElection state configuration self maxTerm = some (next, campaign)) :
    state.term < next.term ∧ next.term ≤ maxTerm ∧ campaign.term = next.term ∧ next.votedFor = some self := by
  by_cases ready : isVoter configuration self = true ∧ state.term < maxTerm
  · rw [startElection, ite_eq_left ready] at started
    obtain ⟨rfl, rfl⟩ := Prod.mk.inj (Option.some.inj started)
    have below := UInt64.lt_iff_toNat_lt.mp ready.2
    have fits := maxTerm.toNat_lt
    have add : (state.term + 1).toNat = state.term.toNat + 1 := by
      rw [UInt64.toNat_add]
      apply Nat.mod_eq_of_lt
      change state.term.toNat + 1 < 2 ^ 64
      omega
    refine ⟨UInt64.lt_iff_toNat_lt.mpr ?_, UInt64.le_iff_toNat_le.mpr ?_, rfl, rfl⟩
    · change state.term.toNat < (state.term + 1).toNat
      omega
    · change (state.term + 1).toNat ≤ maxTerm.toNat
      omega
  · simp [startElection, ready] at started

/-- A candidate sends the disk tip it had when it voted for itself. -/
theorem startElection_keeps_tip {state next : State} {configuration self maxTerm campaign}
    (started : startElection state configuration self maxTerm = some (next, campaign)) :
    next.lastLogIndex = state.lastLogIndex ∧ next.lastLogTerm = state.lastLogTerm := by
  unfold startElection at started
  split at started
  · obtain ⟨rfl, rfl⟩ := Prod.mk.inj (Option.some.inj started)
    exact ⟨rfl, rfl⟩
  · contradiction

/-- The campaign takes its identity from the replica that started it.
The only vote it can count before replies arrive is its own vote. -/
theorem startElection_self_vote (state next : State) (configuration : Configuration) (peer limit : UInt64)
    (campaign : Campaign) (started : startElection state configuration peer limit = some (next, campaign)) :
    campaign.candidate = peer ∧ campaign.votes = [peer] := by
  unfold startElection at started
  split at started
  · obtain ⟨_, rfl⟩ := Prod.mk.inj (Option.some.inj started)
    exact ⟨rfl, rfl⟩
  · contradiction

structure VoteReply where
  peer : UInt64
  requestTerm : UInt64
  term : UInt64
  granted : Bool

/-- Count only grants for this election. A reply from a higher term must also
reach the replica's term handler so it can step down. -/
def recordGrant (configuration : Configuration) (campaign : Campaign) (reply : VoteReply) : Campaign :=
  -- A delayed grant can name the right peer and the wrong election. Check the request and
  -- reply terms before counting it.
  if reply.requestTerm = campaign.term ∧ reply.term = campaign.term ∧ reply.granted = true ∧
      isVoter configuration reply.peer = true ∧ !campaign.votes.contains reply.peer then
    { campaign with votes := reply.peer :: campaign.votes }
  else
    campaign

/-- A reply can change the vote list. It cannot change who is running or
start a campaign in another term. -/
theorem recordGrant_keeps_candidate_term (configuration : Configuration) (campaign : Campaign) (reply : VoteReply) :
    (recordGrant configuration campaign reply).candidate = campaign.candidate ∧
      (recordGrant configuration campaign reply).term = campaign.term := by
  unfold recordGrant
  split <;> exact ⟨rfl, rfl⟩

def elected (configuration : Configuration) (campaign : Campaign) : Bool :=
  hasQuorum configuration (campaign.votes.contains ·)

theorem staleGrant_unchanged (configuration : Configuration) (campaign : Campaign) (reply : VoteReply)
    (stale : reply.requestTerm ≠ campaign.term) :
    (recordGrant configuration campaign reply).votes = campaign.votes := by
  simp [recordGrant, stale]

private theorem campaignQuorumsIntersect (configuration : Configuration) (first second : Campaign)
    (firstWon : elected configuration first = true) (secondWon : elected configuration second = true) :
    ∃ voter, first.votes.contains voter = true ∧ second.votes.contains voter = true := by
  cases configuration with
  | stable voters =>
    obtain ⟨voter, _, firstVote, secondVote⟩ := Foundation.majorities_intersect voters _ _ firstWon secondWon
    exact ⟨voter, firstVote, secondVote⟩
  | joint oldVoters _ =>
    have firstOld := (Bool.and_eq_true_iff.mp firstWon).1
    have secondOld := (Bool.and_eq_true_iff.mp secondWon).1
    obtain ⟨voter, _, firstVote, secondVote⟩ := Foundation.majorities_intersect oldVoters _ _ firstOld secondOld
    exact ⟨voter, firstVote, secondVote⟩

/-- Two grants from the same vote record in one term name one candidate. -/
theorem same_candidate_of_recorded_grants (first second : Campaign)
    (voteAt : UInt64 → UInt64 → Option UInt64) (voter : UInt64) (sameTerm : first.term = second.term)
    (firstGrant : voteAt voter first.term = some first.candidate)
    (secondGrant : voteAt voter second.term = some second.candidate) :
    first.candidate = second.candidate := by
  rw [← sameTerm] at secondGrant
  exact Option.some.inj (firstGrant.symm.trans secondGrant)

/-- In one term, two successful campaigns under the same configuration need
a grant from the same voter. Each counted grant must match that voter's
recorded vote in this term. -/
theorem elected_same_candidate (configuration : Configuration) (first second : Campaign)
    (voteAt : UInt64 → UInt64 → Option UInt64) (sameTerm : first.term = second.term)
    (firstRecorded : ∀ voter, first.votes.contains voter → voteAt voter first.term = some first.candidate)
    (secondRecorded : ∀ voter, second.votes.contains voter → voteAt voter second.term = some second.candidate)
    (firstWon : elected configuration first = true) (secondWon : elected configuration second = true) :
    first.candidate = second.candidate := by
  -- Find someone who voted in both campaigns. Ask which candidate that voter recorded for
  -- this term.
  obtain ⟨voter, firstVote, secondVote⟩ := campaignQuorumsIntersect configuration first second firstWon secondWon

  exact same_candidate_of_recorded_grants first second voteAt voter sameTerm
    (firstRecorded voter firstVote) (secondRecorded voter secondVote)

private def candidate : Campaign := { candidate := 1, term := 5, votes := [1] }
private def voters : Configuration := .stable [1, 2, 3]

example : elected voters (recordGrant voters candidate { peer := 2, requestTerm := 5, term := 5, granted := true }) =
    true := by decide

example : elected voters (recordGrant voters candidate { peer := 2, requestTerm := 4, term := 5, granted := true }) =
    false := by decide

example : elected voters (recordGrant voters candidate { peer := 4, requestTerm := 5, term := 5, granted := true }) =
    false := by decide

example : (recordGrant voters candidate { peer := 1, requestTerm := 5, term := 5, granted := true }).votes = [1] :=
  by decide

example : (startElection { term := 5, votedFor := none, lastLogTerm := 1, lastLogIndex := 2 } voters 1 5).isNone =
    true := by decide

end QuorumKit.Raft
