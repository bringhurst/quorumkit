import QuorumKit.Raft.History.Membership.MembershipDrain

/-!
# Writing a leader's configuration entry

The leader drains its log and asks the core to plan a change. It must
write one configuration record before it can use the new quorum. If
the write fails, the live leader stops. The record can be missing or
survive on reopen. In either case the recovered list comes from disk.

This model starts with decoded log slots. It assumes the host encodes
the voters from the plan. It does not model a torn record that the
storage adapter cannot repair or prove quorum intersection across an
arbitrary cluster history.
-/

namespace QuorumKit.Raft.History.MembershipLog

inductive MembershipWrite where
  | synced
  | failed (survives : Bool)

structure MembershipWriteResult where
  slots : List (Option Configuration)
  live : Option ReplicaState

/-- Use the core's planned state only after the configuration is synced.
An uncertain write can leave a complete new slot without a live leader. -/
def writeMembership (leader : ReplicaState) (slots : List (Option Configuration))
    (committed maxIndex : UInt64) (change : MembershipChange) (result : MembershipWrite) :
    Option MembershipWriteResult := do
  let next ← appendMembership leader committed maxIndex change
  let membership ← activeMembership next
  let written := slots ++ [some membership.configuration]

  -- Cut power at the write. The result tells us which of the two voter lists a restart can
  -- recover.
  match result with
  | .synced => some ⟨written, some next⟩
  | .failed survives => some ⟨if survives then written else slots, none⟩

/-- The on-disk entry is at the index picked by the core. Reopen selects
the planned membership when the complete entry survived. Without the
entry, reopen searches the old prefix. A failed result has no live state. -/
theorem writeMembership_recovery {leader next : ReplicaState} {committed maxIndex : UInt64}
    {change : MembershipChange} (appended : appendMembership leader committed maxIndex change = some next)
    (snapshot : Membership) (slots : List (Option Configuration))
    (tip : snapshot.index + slots.length = leader.hard.lastLogIndex.toNat) (result : MembershipWrite) :
    ∃ updated output, activeMembership next = some updated ∧
      writeMembership leader slots committed maxIndex change result = some output ∧
      match result with
      | .synced => output.live = some next ∧ recover snapshot output.slots = updated
      | .failed true => output.live = none ∧ recover snapshot output.slots = updated
      | .failed false => output.live = none ∧ output.slots = slots := by
  obtain ⟨_, updated, _, active, index, _⟩ := appendMembership_has_plan leader next committed maxIndex change appended
  have recovered : recover snapshot (slots ++ [some updated.configuration]) = updated := by
    rw [recover_append, tip, latest]
    simp only [latest, Option.map_some, Option.none_or, Option.getD_some]
    cases updated
    simp_all
  cases result with
  | synced =>
    exact ⟨updated, ⟨slots ++ [some updated.configuration], some next⟩, active,
      by simp [writeMembership, appended, active], rfl, recovered⟩
  | failed survives =>
    cases survives
    · exact ⟨updated, ⟨slots, none⟩, active, by simp [writeMembership, appended, active], rfl, rfl⟩
    · exact ⟨updated, ⟨slots ++ [some updated.configuration], none⟩, active,
        by simp [writeMembership, appended, active], rfl, recovered⟩

/-- The configuration write can change the recovered voters without
moving the commit boundary. If a failed write leaves its record, it
is the one pending change. The log certificate does not make the old
leader live again. -/
theorem writeMembership_keeps_boundary {snapshot slots boundary leader next committed limit change result output}
    (source : LeaderLog snapshot slots boundary)
    (active : activeMembership leader = some (recover snapshot slots))
    (tip : leader.hard.lastLogIndex.toNat = snapshot.index + slots.length)
    (atCommit : committed.toNat = snapshot.index + boundary)
    (appended : appendMembership leader committed limit change = some next)
    (written : writeMembership leader slots committed limit change result = some output) :
    LeaderLog snapshot output.slots boundary := by
  obtain ⟨_, planned, _, selected, index, _⟩ := appendMembership_has_plan _ _ _ _ _ appended

  -- The drain check puts the new entry just beyond the committed prefix. No other pending
  -- change can hide between them.
  have drained := appendMembership_drains_log _ _ _ _ _ appended
  have atEnd := congrArg UInt64.toNat drained
  rw [atCommit, tip] at atEnd
  have nextActive : activeMembership next = some ⟨snapshot.index + slots.length + 1, planned.configuration⟩ := by
    have position : planned.index = snapshot.index + slots.length + 1 := index.trans (by rw [tip])
    simpa only [← position] using selected
  have survives := LeaderLog.configuration source active tip (by omega) (drained ▸ appended) nextActive
  cases result with
  | synced =>
    simp [writeMembership, appended, selected] at written
    subst output
    exact survives
  | failed kept =>
    cases kept <;> simp [writeMembership, appended, selected] at written <;> subst output
    · exact source
    · exact survives

end QuorumKit.Raft.History.MembershipLog
