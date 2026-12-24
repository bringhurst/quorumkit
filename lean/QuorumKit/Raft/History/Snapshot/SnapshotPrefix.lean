import QuorumKit.Raft.History.Read.ObservationOrder
import QuorumKit.Raft.Snapshot

/-!
# Keeping a suffix across snapshot install

A snapshot replaces the commands through its last index with their
applied value. Before keeping a local suffix, the receiver compares
its term at that index. The comparison identifies the same original
write and the same prefix, including after the source has restarted.
The command list in this proof describes the image. It is not stored
alongside the snapshot bytes.
-/

namespace QuorumKit.Raft.History

/-- A committed image and a disk that matches its last term have the same
commands through that boundary. Replacing the prefix leaves the same log. -/
theorem StorageReached.snapshot_prefix_matches_disk {voters cluster} (reached : StorageReached voters cluster)
    (peer : Peer) {image : List Entry} (committed : image <+: committedEntries cluster.commits)
    {offset : Nat} (length : image.length = offset + 1) {last localEntry : Entry}
    (boundary : image[offset]? = some last) (stored : (cluster.nodes peer).entries[offset]? = some localEntry)
    (sameTerm : last.term = localEntry.term) : image ++ (cluster.nodes peer).entries.drop (offset + 1) =
      (cluster.nodes peer).entries := by
  obtain ⟨tail, whole⟩ := committed
  have present : (committedEntries cluster.commits)[offset]? = some last := by
    rw [← whole, List.getElem?_append_left (by omega : offset < image.length)]
    exact boundary
  have origin := reached.committed_prefix_was_proposed present
  have disk := reached.replica_prefix_was_proposed peer offset localEntry stored
  have shared := (reached.same_term_same_origin origin disk sameTerm).2
  rw [← whole, List.take_append_of_le_length (Nat.le_of_eq length.symm), ← length, List.take_length] at shared
  rw [shared, length, List.take_append_drop]

/-- Start with the value captured by the source. If the install planner
keeps the receiver's suffix, replaying it gives the same result as running
the receiver's original log. The image may arrive after other commits,
crashes, and interrupted appends. -/
theorem Application.Reached.snapshot_kept_suffix {voters source target}
    (captured : Application.Reached voters source) (delivery : StorageContinues voters source.cluster target)
    (sender receiver : Peer) (initial : α) (run : α → Entry → α)
    {offset : Nat} (length : source.applied sender = offset + 1) {last : Entry}
    (boundary : (source.appliedEntries sender)[offset]? = some last)
    {replica next : ReplicaState} {committed index : UInt64} (position : index.toNat = offset + 1)
    (planned : installSnapshot replica committed index last.term
      (((target.nodes receiver).entries[offset]?).map Entry.term) = some (next, true)) :
    ((target.nodes receiver).entries.drop index.toNat).foldl run (source.machineState sender initial run) =
      (target.nodes receiver).entries.foldl run initial := by
  have matched := (installSnapshot_keeps_tip replica next committed index last.term _ planned).2.2

  -- Trace the matching term at the boundary to a local entry. Log matching will tell us
  -- what came before it.
  obtain ⟨localEntry, stored, sameTerm⟩ := Option.map_eq_some_iff.mp matched
  have image := (captured.applied_prefix sender).trans (delivery.committed_entries_grow captured.cluster_reached)
  have prefixEq := (delivery.reached captured.cluster_reached).snapshot_prefix_matches_disk receiver image length boundary
    stored sameTerm.symm
  rw [position, Application.machineState, ← List.foldl_append, prefixEq]

end QuorumKit.Raft.History
