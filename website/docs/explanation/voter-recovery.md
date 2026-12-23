---
sidebar_label: Voters after a crash
---

# Who votes when the disk says “maybe”?

A leader writes a joint configuration. Sync fails. The leader stops.

Did the voters change?

Open the log. If the complete record survived, the next campaign uses
the joint list. If it vanished, the campaign uses the previous list.
The [write model][membership-write] needs the host to encode the planned
voters and recover complete records.

That leaves us with a funny situation. Two machines can agree on every
byte either one calls committed, and still disagree on who gets to vote.

## Draw a line after the last commit

```text
known to the proof       | might survive a failed write
old ... data ... data    | joint
old ... data ... joint   | final
```

How many pending configuration records can sit on the right? At most
one. [MembershipDrain][membership-drain] tracks this line. The leader
must commit the outstanding log before it appends another configuration.
The proof can remember the line across restart. A replica still has to
relearn commit.

[MembershipCampaign][membership-campaign] compares cuts before and after
one change, even two competing plans from the same prefix. Both ways
into joint consensus need the old majority. Both ways out need the new
one. [MembershipOverlap][membership-overlap] extends the comparison across
different snapshot cuts when the shared logical prefix covers both
commit boundaries. The [whole-history proof](./changing-voters.md)
explains when we get to assume that overlap.

## Check the arithmetic at the disk boundary

- [MembershipLog][membership-log] scans decoded entries. Replace the prefix
  with a snapshot containing the voters **at its cut**. Scan the suffix.
  You should get the same active list.
- [MembershipStorage][membership-storage] traces an interrupted edit to
  the old receiver log or the sender's log when it sent the request.
  The voters through the old commit must agree.
- [MembershipCommit][membership-commit] connects `Native.commit_spec` to
  the boundary. Subtract the snapshot index from the absolute commit
  index. Check the term window and each durable match. These storage
  lemmas use fixed-voter histories for the underlying votes and writes.

[Crash during two competing changes](/compat/braft/simulation) with `--competing`.

[membership-write]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Runtime/MembershipWrite.lean
[membership-drain]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Runtime/MembershipDrain.lean
[membership-campaign]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Runtime/MembershipCampaign.lean
[membership-overlap]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Runtime/MembershipOverlap.lean
[membership-log]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Runtime/MembershipLog.lean
[membership-storage]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Runtime/MembershipStorage.lean
[membership-commit]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Runtime/MembershipCommit.lean
