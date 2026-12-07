import QuorumKit.Replica

/-!
# Snapshot install

Accept the leader's term before fetching a snapshot. At install time,
check the commit index again and keep a suffix only at a matching boundary.
See Raft (ATC 2014), §7 and Figure 13.
-/

namespace QuorumKit

/-- Hear from the leader before fetching its snapshot. Drop volatile election
state even if the leader is in our term. Keep the recorded vote in that case. -/
def hearLeader (state : ReplicaState) (term : UInt64) : ReplicaState :=
  if state.hard.term ≤ term then
    { hard := (observeTerm state term).hard, role := .follower }
  else
    state

theorem hearLeader_monotone (state : ReplicaState) (term : UInt64) :
    state.hard.term ≤ (hearLeader state term).hard.term := by
  by_cases current : state.hard.term ≤ term
  · simpa [hearLeader, current] using observeTerm_monotone state term
  · simp [hearLeader, current]

theorem hearLeader_keeps_vote (state : ReplicaState) :
    (hearLeader state state.hard.term).hard.votedFor = state.hard.votedFor := by
  simp [hearLeader, observeTerm]

/-- Install a snapshot ahead of commit. Keep entries after its index only
when the old log has the same term at that index. The host publishes the
snapshot before discarding any old log records. -/
def installSnapshot (state : ReplicaState) (committed index term : UInt64) (boundary : Option UInt64) :
    Option (ReplicaState × Bool) :=
  match state.role with
  | .follower =>
    if committed < index ∧ 0 < term ∧ term ≤ state.hard.term then
      if index < state.hard.lastLogIndex ∧ boundary = some term then
        some ({ hard := state.hard, role := .follower }, true)
      else
        let hard := { state.hard with lastLogIndex := index, lastLogTerm := term }
        some ({ hard, role := .follower }, false)
    else
      none
  | _ => none

theorem installSnapshot_advances_commit (state next : ReplicaState) (committed index term : UInt64)
    (boundary : Option UInt64) (keep : Bool)
    (installed : installSnapshot state committed index term boundary = some (next, keep)) :
    committed < index ∧ index ≤ next.hard.lastLogIndex ∧
      (keep = true → boundary = some term) ∧ next.hard.term = state.hard.term ∧
      next.hard.votedFor = state.hard.votedFor := by
  cases role : state.role with
  | candidate _ _ => simp [installSnapshot, role] at installed
  | leader _ _ _ => simp [installSnapshot, role] at installed
  | follower =>
    by_cases ready : committed < index ∧ 0 < term ∧ term ≤ state.hard.term
    · by_cases matching : index < state.hard.lastLogIndex ∧ boundary = some term
      · simp [installSnapshot, role, ready, matching] at installed
        obtain ⟨rfl, rfl⟩ := installed
        exact ⟨ready.1, UInt64.le_of_lt matching.1, fun _ => matching.2, rfl, rfl⟩
      · simp [installSnapshot, role, ready, matching] at installed
        obtain ⟨rfl, rfl⟩ := installed
        simp [ready.1]
    · simp [installSnapshot, role, ready] at installed

end QuorumKit
