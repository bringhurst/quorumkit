import QuorumKit.ClusterHistory.Runtime.MembershipLog
import QuorumKit.Replica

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

namespace QuorumKit.ClusterHistory.MembershipLog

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

end QuorumKit.ClusterHistory.MembershipLog
