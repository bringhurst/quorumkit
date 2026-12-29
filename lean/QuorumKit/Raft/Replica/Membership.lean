import QuorumKit.Raft.Replica.Replication

/-!
# When can D vote?

A wants to add D. First find the reply that shows D has caught up.
Now suppose A still has a correction at index 7 waiting for a majority.
QuorumKit waits for that correction to commit before writing the change at 8.
`appendMembership_drains_log` spells out this rule.

Follow the joint and final entries in Figure 11 of the
[Raft paper](https://raft.github.io/raft.pdf), §6. See also
[Ongaro's thesis](https://web.stanford.edu/~ouster/cgi-bin/papers/OngaroPhD.pdf),
§4.2.1 on catching up and §4.3 on joint consensus.
-/

namespace QuorumKit.Raft

/-- Use the election's configuration until the leader writes a newer one. -/
def activeMembership (state : ReplicaState) : Option Membership :=
  match state.role with
  | .leader configuration .. => some (state.leaderMembership.getD { index := 0, configuration })
  | _ => none

inductive ChangeAdmission where
  | rejected
  | busy
  | ready
  deriving DecidableEq

/-- Alice adds B and removes it again in the same term. Bob's old voter
list matches, so check the index too. The host checks the group name
and passes the index from its log or snapshot. That index can move
past `current.index` when a snapshot covers the last change.

The owner holds `busy` throughout catch-up and leadership transfer.
After the joint write the log itself rules out a second change. -/
def checkChange (state : ReplicaState) (committed index : UInt64) (busy : Bool)
    (expectedTerm expectedIndex : UInt64) (expectedVoters : List UInt64) : ChangeAdmission :=
  if state.hard.term ≠ expectedTerm then .rejected
  else match activeMembership state with
    | none => .rejected
    | some current =>
      if busy || committed != state.hard.lastLogIndex then .busy
      else match current.configuration with
        | .joint .. => .busy
        | .stable voters =>
          if current.index ≤ index.toNat ∧ index ≤ committed ∧ index = expectedIndex ∧
              voters.Perm expectedVoters then .ready
          else .rejected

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

  -- During the first step both quorums cover the outgoing voters. During the final step
  -- both cover the incoming voters.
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

end QuorumKit.Raft
