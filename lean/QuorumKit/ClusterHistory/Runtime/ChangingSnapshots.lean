import QuorumKit.ClusterHistory.Runtime.ChangingVoters
import QuorumKit.ClusterHistory.Runtime.SnapshotVoters

/-!
# Reopen a committed image after voter changes

Use the recorded commit to describe the image. The full logical log
stands for the history behind an older image and its physical suffix.
Recovery only reads the physical suffix. The proof also uses the
logical log to compare what was committed before and after publication.
-/

namespace QuorumKit.ClusterHistory.Changing

/-- The part of a replica's logical log still on disk. -/
def Run.snapshotDisk (run : Run) (peer : Peer) (base : Nat) : SnapshotRecovery.Disk :=
  ⟨base, (run.cluster.nodes peer).entries.drop base⟩

private theorem Run.snapshotDisk_term {run : Run} {base offset : Nat} (peer : Peer) (advances : base < offset + 1) :
    (run.snapshotDisk peer base).termAt (offset + 1) = ((run.cluster.nodes peer).entries[offset]?).map Entry.term := by
  simp only [Run.snapshotDisk, SnapshotRecovery.Disk.termAt, ite_eq_left advances, List.getElem?_drop]
  congr 2
  omega

private theorem Run.snapshotDisk_suffix {run : Run} {base index : Nat} (peer : Peer) (advances : base ≤ index) :
    (run.snapshotDisk peer base).suffix index = (run.cluster.nodes peer).entries.drop index := by
  simp [Run.snapshotDisk, SnapshotRecovery.Disk.suffix, Nat.add_sub_of_le advances]

/-- The published image and the recovered suffix still cover the
receiver's known commit. Matching terms at the boundary rebuild the
receiver's entire logical log. This is a single install in a reached
history and includes every modeled cut after publication. -/
theorem Reached.reopen_snapshot {rules : Rules} {run : Run} (reached : Reached rules run)
    {record : CommitRecord} (recorded : record ∈ run.cluster.commits) (peer : Peer) {base offset : Nat}
    (advances : base < offset + 1) (beforeImage : (run.cluster.nodes peer).committed ≤ offset + 1)
    {last : Entry} (boundary : record.entries[offset]? = some last) {after : SnapshotRecovery.Disk}
    (published : SnapshotRecovery.Published (run.snapshotDisk peer base) (offset + 1) last.term after) :
    ∃ suffix, after.recoverSuffix (offset + 1) last.term true = some suffix ∧
      (record.entries.take (offset + 1) ++ suffix).take (run.cluster.nodes peer).committed =
        (run.cluster.nodes peer).entries.take (run.cluster.nodes peer).committed ∧
      ((run.snapshotDisk peer base).termAt (offset + 1) = some last.term →
        record.entries.take (offset + 1) ++ suffix = (run.cluster.nodes peer).entries) := by
  have imageFits := Nat.succ_le_of_lt (List.getElem?_eq_some_iff.mp boundary).1
  have old := reached.known_commit_matches_record recorded peer (Nat.le_refl _) (Nat.le_trans beforeImage imageFits)
  refine ⟨_, published.recover advances, ?_, ?_⟩
  · rw [List.take_append_of_le_length (by simpa only [List.length_take_of_le imageFits] using beforeImage),
      List.take_take, Nat.min_eq_left beforeImage, ← old]
  · intro matchTerm
    obtain ⟨entry, stored, term⟩ := Option.map_eq_some_iff.mp ((run.snapshotDisk_term peer advances).symm ▸ matchTerm)
    have common := ((reached.commit_matches_disk recorded peer) offset last entry boundary stored term.symm).2
    rw [SnapshotRecovery.Disk.installedSuffix, ite_eq_left matchTerm, run.snapshotDisk_suffix peer (Nat.le_of_lt advances),
      common, List.take_append_drop]

/-- Save the voters through the last entry in the image. Its index is
the last applied index, even when a configuration entry predates it. -/
def Rules.snapshotMembership (rules : Rules) (entries : List Entry) : Membership :=
  ⟨entries.length, (rules.membership { entries }).configuration⟩

/-- A matching image keeps the receiver's active voters. The image
covers any configuration at or below its boundary. Reopen can still
find a newer configuration in the suffix. -/
theorem Reached.reopen_matching_snapshot_voters {rules : Rules} {run : Run} (reached : Reached rules run)
    {record : CommitRecord} (recorded : record ∈ run.cluster.commits) (peer : Peer) {base offset : Nat}
    (advances : base < offset + 1) (beforeImage : (run.cluster.nodes peer).committed ≤ offset + 1)
    {last : Entry} (boundary : record.entries[offset]? = some last) {after : SnapshotRecovery.Disk}
    (published : SnapshotRecovery.Published (run.snapshotDisk peer base) (offset + 1) last.term after)
    (matchTerm : (run.snapshotDisk peer base).termAt (offset + 1) = some last.term) :
    (after.recoverVoters (fun entry => (rules.decode entry.command).configuration)
      (rules.snapshotMembership (record.entries.take (offset + 1))) last.term true).map Membership.configuration =
      some (rules.membership (run.cluster.nodes peer)).configuration := by
  have imageFits := Nat.succ_le_of_lt (List.getElem?_eq_some_iff.mp boundary).1
  obtain ⟨suffix, same, _, rebuild⟩ := reached.reopen_snapshot recorded peer advances beforeImage boundary published
  let image := record.entries.take (offset + 1)
  let decode := fun entry : Entry => (rules.decode entry.command).configuration
  have index : (rules.snapshotMembership image).index = offset + 1 := List.length_take_of_le imageFits
  change (after.recoverVoters decode (rules.snapshotMembership image) last.term true).map Membership.configuration = _
  simp only [SnapshotRecovery.Disk.recoverVoters, index, same, Option.map_some, Option.some.injEq]
  change (MembershipLog.recover (rules.snapshotMembership image) (suffix.map decode)).configuration =
    (MembershipLog.recover rules.base ((run.cluster.nodes peer).entries.map decode)).configuration
  rw [← rebuild matchTerm, List.map_append, MembershipLog.recover_append, List.length_map]
  simp only [Rules.snapshotMembership, Rules.base, Nat.zero_add, MembershipLog.recover, Rules.membership,
    Rules.slots, decode]
  cases MembershipLog.latest image.length (suffix.map decode) <;> rfl

end QuorumKit.ClusterHistory.Changing
