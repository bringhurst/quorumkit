import QuorumKit.Raft.History.Log.LogMatching
import QuorumKit.Raft.History.Persistence.AppendStorage
import QuorumKit.Raft.History.Membership.MembershipDrain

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

namespace QuorumKit.Raft.History.MembershipLog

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

/-- A copy of a log prefix inherits its membership boundary up to its
last slot. A short copy of the committed prefix has no pending change.
This says nothing about the receiver's in-memory commit index. -/
theorem LeaderLog.of_prefix {snapshot log copied committed} (source : LeaderLog snapshot log committed)
    (prefixOfSource : copied <+: log) : LeaderLog snapshot copied (min committed copied.length) := by
  -- Did the copy reach the commit point? A shorter copy can cover only part of the
  -- committed prefix.
  by_cases keeps : committed ≤ copied.length
  · rw [Nat.min_eq_left keeps, List.prefix_iff_eq_take.mp prefixOfSource]
    exact source.cut keeps
  · rw [Nat.min_eq_right (Nat.le_of_not_ge keeps)]
    exact .start copied

/-- Carry the membership rule through an interrupted follower write.
A cut can leave a prefix of the receiver's old log. A replacement can
leave a prefix of the log that produced the send. Each branch uses the
boundary of that source, up to the last surviving slot. The caller must
establish valid boundaries for those sources. The append history still
uses fixed voters. -/
theorem failed_append_recovers_membership_log {voters atSend before append prev count stopped disk}
    (reached : StorageReached voters atSend) (later : StorageContinues voters atSend before)
    (made : (atSend.nodes append.sender).makeAppend append.sender append.recipient prev count = some append)
    (failed : (before.nodes append.recipient).afterFailedAppend append disk = some stopped)
    (decode : Entry → Option Configuration) (snapshot : Membership) {receiverCommit senderCommit : Nat}
    (receiver : LeaderLog snapshot ((before.nodes append.recipient).entries.map decode) receiverCommit)
    (sender : LeaderLog snapshot ((atSend.nodes append.sender).entries.map decode) senderCommit) :
    (stopped.entries <+: (before.nodes append.recipient).entries ∧
      LeaderLog snapshot (stopped.entries.map decode) (min receiverCommit stopped.entries.length)) ∨
    (stopped.entries <+: (atSend.nodes append.sender).entries ∧
      LeaderLog snapshot (stopped.entries.map decode) (min senderCommit stopped.entries.length)) := by
  rcases reached.failed_append_uses_sent_or_local_log later made failed with old | sent
  · exact Or.inl ⟨old, by simpa only [List.length_map] using receiver.of_prefix (old.map decode)⟩
  · exact Or.inr ⟨sent, by simpa only [List.length_map] using sender.of_prefix (sent.map decode)⟩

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

end QuorumKit.Raft.History.MembershipLog
