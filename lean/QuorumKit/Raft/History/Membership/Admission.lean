import QuorumKit.Raft.History.Read.MembershipRead

/-!
# Can Bob still add D?

Bob read A, B and C. Alice added D and removed it again. The voters
match Bob's list. Each joint or final entry moved the index forward.
See Ongaro's thesis, §4.2.1 and §4.3.

The owner checks the group and passes the latest index on disk. It runs
one event at a time and marks the group busy during learner catch-up or
leadership transfer. The proof uses the same peer numbers as the election.
-/

namespace QuorumKit.Raft.History.MembershipLog

/-- Result 2 lets the owner reserve a change. The active list comes from
this leader's election or a later entry. A snapshot can move its index. -/
theorem change_ready {state : ReplicaState} {committed index term expected : UInt64}
    {busy : Bool} {peers : Array UInt64} :
    Native.checkChange state committed index busy term expected peers = 2 ↔
      state.hard.term = term ∧ busy = false ∧ committed = state.hard.lastLogIndex ∧
      index ≤ committed ∧ index = expected ∧
      ∃ position voters, activeMembership state = some ⟨position, .stable voters⟩ ∧
        position ≤ index.toNat ∧ voters.Perm peers.toList := by
  have code : Native.checkChange state committed index busy term expected peers = 2 ↔
      checkChange state committed index busy term expected peers.toList = .ready := by
    unfold Native.checkChange
    cases checkChange state committed index busy term expected peers.toList <;> decide
  rw [code]

  cases active : activeMembership state with
  | none => simp [checkChange, active]
  | some current =>
    obtain ⟨position, configuration⟩ := current
    cases configuration <;> simp [checkChange, active, and_assoc] <;> grind

/-- The first caller has reserved the change. No second caller can
reserve the group, even with the same approval. -/
theorem change_reserved (state : ReplicaState) (committed index term expected : UInt64) (peers : Array UInt64) :
    Native.checkChange state committed index true term expected peers ≠ 2 := by
  simp [change_ready]

/-- The joint entry uses the approved voters on its old side. Until
Raft finishes that entry, even a caller who knows its index must wait. -/
theorem change_joint {state next : ReplicaState} {committed index term expected limit : UInt64}
    {busy : Bool} {peers : Array UInt64} {target : List UInt64}
    (ready : Native.checkChange state committed index busy term expected peers = 2)
    (written : appendMembership state committed limit (.start target) = some next) :
    ∃ old, old.Perm peers.toList ∧
      activeMembership next = some ⟨committed.toNat + 1, .joint old target⟩ ∧
      ∀ commit version term' expected' peers',
        Native.checkChange next commit version false term' expected' peers' ≠ 2 := by
  obtain ⟨_, _, tip, _, _, position, old, active, _, voters⟩ := change_ready.mp ready
  obtain ⟨current, updated, source, after, index, planned⟩ := appendMembership_has_plan _ _ _ _ _ written
  cases Option.some.inj (source.symm.trans active)

  -- A successful start writes the two lists at the next free index.
  have joint : updated = ⟨committed.toNat + 1, .joint old target⟩ := by
    rw [← tip] at index
    simp [planMembership, index] at planned
    exact planned.2.2.symm

  rw [joint] at after

  refine ⟨old, voters, after, ?_⟩
  intros
  simp [change_ready, after]

/-- Within one leader's log, an accepted plan rules out every voter
change since the prefix Bob read. This includes a return to his original
list and a snapshot that covers both changes. -/
theorem unchanged_since_read {base : Membership} {before later : List (Option Configuration)}
    {image cut : Nat} (readImage : image ≤ before.length) (currentImage : cut ≤ (before ++ later).length)
    {state : ReplicaState} {committed index term expected : UInt64} {busy : Bool} {peers : Array UInt64}
    (read : (appliedVoters base before image before.length).index = expected.toNat)
    (disk : (recover (snapshotAt base (before ++ later) cut) ((before ++ later).drop cut)).index = index.toNat)
    (ready : Native.checkChange state committed index busy term expected peers = 2) :
    latest (base.index + before.length) later = none := by
  obtain ⟨_, _, _, _, rfl, _⟩ := change_ready.mp ready
  rw [applied_voters _ _ readImage (Nat.le_refl _), List.take_length] at read
  have limit := recover_index_le base before
  have floor : index.toNat ≤ base.index + before.length := by
    rw [← read]
    dsimp only
    omega

  -- A surviving change in the suffix would have a strictly later index.
  cases found : latest (base.index + before.length) later with
  | none => rfl
  | some change =>
    have newer := (latest_index found).1
    unfold snapshotAt at disk
    rw [recover_compacted _ _ _ currentImage] at disk
    simp only [recover_append base before later, found, Option.getD_some] at disk
    split at disk
    · dsimp only at disk
      omega
    · omega

end QuorumKit.Raft.History.MembershipLog
