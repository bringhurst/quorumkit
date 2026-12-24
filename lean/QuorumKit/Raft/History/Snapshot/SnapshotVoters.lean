import QuorumKit.Raft.History.Membership.MembershipDrain
import QuorumKit.Raft.History.Membership.MembershipStorage
import QuorumKit.Raft.History.Snapshot.SnapshotRecovery

/-!
# Reopen the voters after snapshot publication

The snapshot gives the voters at its last index. Reopen looks for a
newer configuration only in the suffix that agrees with the image's
boundary. A crash while removing a conflicting suffix cannot bring its
voters back. A matching image, with voters from the covered prefix,
keeps the same active configuration after compaction.
-/

namespace QuorumKit.Raft.History.SnapshotRecovery

/-- Run the membership scan only after log recovery accepts the image
and selects the suffix. `image.index` is the last index in the image. -/
def Disk.recoverVoters (disk : Disk) (decode : Entry → Option Configuration)
    (image : Membership) (term : UInt64) (verified : Bool) : Option Membership :=
  (disk.recoverSuffix image.index term verified).map fun suffix => MembershipLog.recover image (suffix.map decode)

/-- Recover the same voters as a completed install at every crash cut
after publication. -/
theorem Published.recover_voters {disk after : Disk} {image : Membership} {term : UInt64}
    (crashed : Published disk image.index term after) (advances : disk.base < image.index)
    (decode : Entry → Option Configuration) :
    after.recoverVoters decode image term true =
      some (MembershipLog.recover image ((disk.installedSuffix image.index term).map decode)) := by
  rw [Disk.recoverVoters, crashed.recover advances]
  rfl

/-- A log that disagrees with the image can still have configuration
entries on disk. Reopen discards that log and uses the image's voters. -/
theorem Published.recover_image_voters {disk after : Disk} {image : Membership} {term : UInt64}
    (crashed : Published disk image.index term after) (advances : disk.base < image.index)
    (mismatch : disk.termAt image.index ≠ some term) (decode : Entry → Option Configuration) :
    after.recoverVoters decode image term true = some image := by
  -- A mismatch discards the suffix. The snapshot is then our only source for the voter
  -- list.
  rw [crashed.recover_voters advances, Disk.installedSuffix, ite_eq_right mismatch]
  rfl

/-- When the boundary matches and the snapshot uses the voters from
that prefix, reopening reads the same active voters as the whole log.
The comparison uses configurations because the image can move the
fallback index forward across data entries. -/
theorem Published.recover_matching_voters {disk after : Disk} {image : Membership} {term : UInt64}
    (crashed : Published disk image.index term after) (advances : disk.base < image.index)
    (matchesTerm : disk.termAt image.index = some term) (decode : Entry → Option Configuration)
    (baseVoters : Configuration)
    (fromPrefix : image.configuration =
      (MembershipLog.through decode ⟨disk.base, baseVoters⟩ disk.entries (image.index - disk.base)).configuration) :
    (after.recoverVoters decode image term true).map Membership.configuration =
      some (MembershipLog.recover ⟨disk.base, baseVoters⟩ (disk.entries.map decode)).configuration := by
  have fits : image.index - disk.base ≤ disk.entries.length := by
    rw [Disk.termAt, ite_eq_left advances] at matchesTerm
    cases entry : disk.entries[image.index - disk.base - 1]? with
    | none => simp [entry] at matchesTerm
    | some value =>
      have inside := (List.getElem?_eq_some_iff.mp entry).1
      omega
  rw [crashed.recover_voters advances, Disk.installedSuffix, ite_eq_left matchesTerm, Disk.suffix]
  have preserved := MembershipLog.recover_compacted_configuration ⟨disk.base, baseVoters⟩
    (disk.entries.map decode) (image.index - disk.base) (by simpa only [List.length_map] using fits)
  dsimp only at preserved
  have boundary : disk.base + (image.index - disk.base) = image.index := by omega
  rw [← List.map_take, ← List.map_drop, boundary] at preserved
  rw [MembershipLog.through] at fromPrefix
  rw [← fromPrefix] at preserved
  cases image
  exact congrArg some preserved

/-- A matching image can replace part of a source log's committed
prefix. After publication, all crash cuts recover a suffix that still
has at most one planned configuration above the moved boundary. The
caller identifies the source log and the voters at the image index. -/
theorem Published.recover_matching_membership_log {disk after : Disk} {image : Membership} {term : UInt64}
    (crashed : Published disk image.index term after) (advances : disk.base < image.index)
    (matchesTerm : disk.termAt image.index = some term) (decode : Entry → Option Configuration)
    (baseVoters : Configuration) {committed : Nat}
    (source : MembershipLog.LeaderLog ⟨disk.base, baseVoters⟩ (disk.entries.map decode) committed)
    (covered : image.index - disk.base ≤ committed)
    (fromPrefix : image.configuration =
      (MembershipLog.through decode ⟨disk.base, baseVoters⟩ disk.entries (image.index - disk.base)).configuration) :
    ∃ entries, after.recoverSuffix image.index term true = some entries ∧
      MembershipLog.LeaderLog image (entries.map decode) (disk.base + committed - image.index) := by
  have index : disk.base + (image.index - disk.base) = image.index := by omega
  have atPrefix : MembershipLog.snapshotAt ⟨disk.base, baseVoters⟩ (disk.entries.map decode)
      (image.index - disk.base) = image := by
    simp only [MembershipLog.snapshotAt, index, ← List.map_take]
    rw [MembershipLog.through] at fromPrefix
    rw [← fromPrefix]
  have compacted := source.compact covered
  rw [atPrefix] at compacted
  rw [crashed.recover advances, Disk.installedSuffix, ite_eq_left matchesTerm]
  refine ⟨disk.suffix image.index, rfl, ?_⟩
  simpa only [Disk.suffix, List.map_drop, show committed - (image.index - disk.base) =
    disk.base + committed - image.index by omega] using compacted

end QuorumKit.Raft.History.SnapshotRecovery
