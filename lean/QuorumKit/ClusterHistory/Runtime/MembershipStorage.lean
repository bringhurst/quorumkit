import QuorumKit.ClusterHistory.LogMatching
import QuorumKit.ClusterHistory.Runtime.AppendStorage
import QuorumKit.ClusterHistory.Runtime.MembershipLog

/-!
# Voters in a shared log prefix

A replica can recover a different active configuration when a suffix
write stops early. The voters through any surviving prefix stay the
same. This matters for a joint entry that has committed when the final
entry has yet to reach disk.

The cluster history has fixed voters. Here `decode` assigns a decoded
configuration to each configuration command. Replicas use the same
assignment and start from the same snapshot fallback. These results
compare log contents. They do not use the decoded voters for elections.
-/

namespace QuorumKit.ClusterHistory.MembershipLog

/-- Select the voters through a prefix of `count` slots after the
snapshot. A command without a configuration maps to `none`. -/
def through (decode : Entry → Option Configuration) (snapshot : Membership)
    (entries : List Entry) (count : Nat) : Membership :=
  recover snapshot ((entries.take count).map decode)

/-- A prefix which reaches the requested offset determines the same
voters as the whole log through that offset. -/
theorem through_of_prefix {decode snapshot xs ys count}
    (shared : xs <+: ys) (inside : count ≤ xs.length) :
    through decode snapshot xs count = through decode snapshot ys count := by
  obtain ⟨tail, rfl⟩ := shared
  rw [through, through, List.take_append_of_le_length inside]

/-- The prefix at a shared term and index contains the same configuration
records. This is independent of which records follow it on each disk. -/
theorem matching_voters_through {voters cluster} (reached : StorageReached voters cluster)
    (decode : Entry → Option Configuration) (snapshot : Membership) (a b : Peer) (offset : Nat)
    {x y : Entry} (first : (cluster.nodes a).entries[offset]? = some x)
    (second : (cluster.nodes b).entries[offset]? = some y) (sameTerm : x.term = y.term) :
    through decode snapshot (cluster.nodes a).entries (offset + 1) =
      through decode snapshot (cluster.nodes b).entries (offset + 1) := by
  unfold through
  rw [(reached.log_matching a b offset x y first second sameTerm).2]

/-- A failed append can cut an uncommitted configuration or write a
newer one. Through the old commit index the disk still selects the old
voters. The recovered replica must learn commit again before applying. -/
theorem failed_append_keeps_voters_through {node stopped : Node} {append : Append} {disk : AppendDisk}
    (decode : Entry → Option Configuration) (snapshot : Membership)
    (failed : node.afterFailedAppend append disk = some stopped)
    {count : Nat} (inside : count ≤ min node.committed node.entries.length) :
    through decode snapshot stopped.entries count = through decode snapshot node.entries count := by
  have length : (node.entries.take node.committed).length = min node.committed node.entries.length :=
    List.length_take
  rw [← length] at inside
  calc
    through decode snapshot stopped.entries count = through decode snapshot (node.entries.take node.committed) count :=
      (through_of_prefix (failed_append_keeps_commit failed) inside).symm
    _ = through decode snapshot node.entries count := through_of_prefix (List.take_prefix ..) inside

/-- A snapshot can stand in for a prefix that ends at or before the
position being read. Its voters come from the prefix at the snapshot
index. Later configuration entries keep their original indexes. -/
theorem through_compacted_configuration (decode : Entry → Option Configuration) (snapshot : Membership)
    (entries : List Entry) (applied count : Nat) (earlier : applied ≤ count) (inside : count ≤ entries.length) :
    let boundary := through decode snapshot entries applied
    (through decode ⟨snapshot.index + applied, boundary.configuration⟩ (entries.drop applied)
      (count - applied)).configuration = (through decode snapshot entries count).configuration := by
  dsimp only [through]
  have fits : applied ≤ ((entries.take count).map decode).length := by
    simpa [List.length_take, Nat.min_eq_left inside] using earlier
  have preserved := recover_compacted_configuration snapshot ((entries.take count).map decode) applied fits
  rw [← List.map_take, List.take_take, Nat.min_eq_left earlier, ← List.map_drop, List.drop_take] at preserved
  exact preserved

end QuorumKit.ClusterHistory.MembershipLog
