import QuorumKit.Raft.History.Log.Provenance

/-!
# Log matching

Raft checks the term at one index to compare two prefixes. The index and
term name one original write. That write has the same prefix in every
copy, so the term check also compares the commands that came before it.
-/

namespace QuorumKit.Raft.History

/-- Log Matching, Figure 3 of the Raft paper. If two replicas have the
same term at an index, their logs agree on the entry and every command
before it. This holds after crashes, interrupted appends, and restarts.
The model has fixed voters and no compaction or snapshot installation. -/
theorem StorageReached.log_matching {voters cluster} (reached : StorageReached voters cluster)
    (a b : Peer) (offset : Nat) (x y : Entry)
    (first : (cluster.nodes a).entries[offset]? = some x)
    (second : (cluster.nodes b).entries[offset]? = some y) (sameTerm : x.term = y.term) :
    x = y ∧ (cluster.nodes a).entries.take (offset + 1) = (cluster.nodes b).entries.take (offset + 1) := by
  -- Trace each copy back to the write that created its prefix. Equal terms at this position
  -- point to one writer.
  have originA := reached.replica_prefix_was_proposed a offset x first
  have originB := reached.replica_prefix_was_proposed b offset y second
  exact reached.same_term_same_origin originA originB sameTerm

theorem log_matching {voters cluster} (reached : Reached voters cluster)
    (a b : Peer) (offset : Nat) (x y : Entry)
    (first : (cluster.nodes a).entries[offset]? = some x)
    (second : (cluster.nodes b).entries[offset]? = some y) (sameTerm : x.term = y.term) :
    x = y ∧ (cluster.nodes a).entries.take (offset + 1) = (cluster.nodes b).entries.take (offset + 1) :=
  reached.with_storage.log_matching a b offset x y first second sameTerm

/-- Sharing an index and term also shares the command identity there. -/
theorem same_term_index_same_entry {voters cluster} (reached : Reached voters cluster)
    (a b : Peer) (offset : Nat) (x y : Entry)
    (first : (cluster.nodes a).entries[offset]? = some x)
    (second : (cluster.nodes b).entries[offset]? = some y) (sameTerm : x.term = y.term) : x = y :=
  (log_matching reached a b offset x y first second sameTerm).1

end QuorumKit.Raft.History
