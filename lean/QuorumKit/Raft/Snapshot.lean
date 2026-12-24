import QuorumKit.Raft.Replica

/-!
# Snapshot install

Accept the leader's term before fetching a snapshot. At install time,
check the commit index again and keep a suffix only at a matching boundary.
See Raft (ATC 2014), §7 and Figure 13.
-/

namespace QuorumKit.Raft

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
      -- To keep entries after the image, we need a local entry with the same term at
      -- exactly the image's last index.
      if index < state.hard.lastLogIndex ∧ boundary = some term then
        some ({ hard := state.hard, role := .follower }, true)
      else
        let hard := { state.hard with lastLogIndex := index, lastLogTerm := term }
        some ({ hard, role := .follower }, false)
    else
      none
  | _ => none

/-- Both paths move past commit. Only the path that discards the suffix
changes the log tip. The rest of the hard state stays the same. -/
private theorem installSnapshot_outcome (state next : ReplicaState) (committed index term : UInt64)
    (boundary : Option UInt64) (keep : Bool)
    (installed : installSnapshot state committed index term boundary = some (next, keep)) :
    committed < index ∧
      if keep then next.hard = state.hard ∧ index < state.hard.lastLogIndex ∧ boundary = some term
      else next.hard = { state.hard with lastLogIndex := index, lastLogTerm := term } := by
  cases role : state.role with
  | candidate _ _ => simp [installSnapshot, role] at installed
  | leader _ _ _ => simp [installSnapshot, role] at installed
  | follower =>
    by_cases ready : committed < index ∧ 0 < term ∧ term ≤ state.hard.term
    · by_cases matching : index < state.hard.lastLogIndex ∧ boundary = some term
      · simp [installSnapshot, role, ready, matching] at installed
        obtain ⟨rfl, rfl⟩ := installed
        simp [ready.1, matching.1, matching.2]
      · simp [installSnapshot, role, ready, matching] at installed
        obtain ⟨rfl, rfl⟩ := installed
        simp [ready.1]
    · simp [installSnapshot, role, ready] at installed

/-- A kept suffix leaves the log tip where it was. The term at the snapshot
boundary agrees with the local term at that same index. -/
theorem installSnapshot_keeps_tip (state next : ReplicaState) (committed index term : UInt64)
    (boundary : Option UInt64)
    (installed : installSnapshot state committed index term boundary = some (next, true)) :
    next.hard = state.hard ∧ index < state.hard.lastLogIndex ∧ boundary = some term := by
  simpa using (installSnapshot_outcome state next committed index term boundary true installed).2

/-- When no suffix stays, the snapshot position becomes the new log tip. -/
theorem installSnapshot_replaces_tip (state next : ReplicaState) (committed index term : UInt64)
    (boundary : Option UInt64)
    (installed : installSnapshot state committed index term boundary = some (next, false)) :
    next.hard = { state.hard with lastLogIndex := index, lastLogTerm := term } := by
  simpa using (installSnapshot_outcome state next committed index term boundary false installed).2

/-- The planner discards the suffix only at a mismatching boundary or
when there are no entries beyond the image. -/
theorem installSnapshot_discard_reason (state next : ReplicaState) (committed index term : UInt64)
    (boundary : Option UInt64)
    (installed : installSnapshot state committed index term boundary = some (next, false)) :
    state.hard.lastLogIndex ≤ index ∨ boundary ≠ some term := by
  cases role : state.role with
  | candidate _ _ | leader _ _ _ => simp [installSnapshot, role] at installed
  | follower =>
    by_cases matching : index < state.hard.lastLogIndex
    · right
      intro sameTerm
      simp [installSnapshot, role, matching, sameTerm] at installed
    · exact Or.inl (UInt64.le_iff_toNat_le.mpr
        (Nat.le_of_not_gt fun newer => matching (UInt64.lt_iff_toNat_lt.mpr newer)))

theorem installSnapshot_advances_commit (state next : ReplicaState) (committed index term : UInt64)
    (boundary : Option UInt64) (keep : Bool)
    (installed : installSnapshot state committed index term boundary = some (next, keep)) :
    committed < index ∧ index ≤ next.hard.lastLogIndex ∧
      (keep = true → boundary = some term) ∧ next.hard.term = state.hard.term ∧
      next.hard.votedFor = state.hard.votedFor := by
  have advanced := (installSnapshot_outcome state next committed index term boundary keep installed).1
  cases keep with
  | false =>
    have updated := installSnapshot_replaces_tip state next committed index term boundary installed
    simp [updated, advanced]
  | true =>
    obtain ⟨unchanged, within, matching⟩ := installSnapshot_keeps_tip state next committed index term boundary installed
    simp [unchanged, advanced, UInt64.le_of_lt within, matching]

end QuorumKit.Raft
