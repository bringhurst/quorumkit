import QuorumKit.ClusterHistory.Log.Provenance

/-!
# Log matching

Raft checks the term at one index to compare two prefixes. The index and
term name one original write. That write has the same prefix in every
copy, so the term check also compares the commands that came before it.
-/

namespace QuorumKit.ClusterHistory

/-- Log Matching, Figure 3 of the Raft paper. If two replicas have the
same term at an index, their logs agree on the entry and every command
before it. This holds at every reached state, including after a crash
and restart. The model has no log compaction or snapshot installation. -/
theorem log_matching {voters cluster} (reached : Reached voters cluster)
    (a b : Peer) (offset : Nat) (x y : Entry)
    (first : (cluster.nodes a).entries[offset]? = some x)
    (second : (cluster.nodes b).entries[offset]? = some y) (sameTerm : x.term = y.term) :
    x = y ∧ (cluster.nodes a).entries.take (offset + 1) = (cluster.nodes b).entries.take (offset + 1) := by
  have originA := replica_prefix_was_proposed reached a offset x first
  have originB := replica_prefix_was_proposed reached b offset y second
  exact same_term_same_origin reached originA originB sameTerm

/-- Sharing an index and term also shares the command identity there. -/
theorem same_term_index_same_entry {voters cluster} (reached : Reached voters cluster)
    (a b : Peer) (offset : Nat) (x y : Entry)
    (first : (cluster.nodes a).entries[offset]? = some x)
    (second : (cluster.nodes b).entries[offset]? = some y) (sameTerm : x.term = y.term) : x = y :=
  (log_matching reached a b offset x y first second sameTerm).1

end QuorumKit.ClusterHistory
