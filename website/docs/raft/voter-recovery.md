---
slug: /explanation/voter-recovery
sidebar_label: Voters after a crash
---

# Who votes when the disk says “maybe”?

The north office is replacing the Registry's three voters, A, B and C,
with X, Y and Z. The leader (A) writes the joint list. The disk reports
an error during sync and the leader stops.

It's Monday morning. Which computers must be on for the north office
to win an election?

Open A's log. If the complete record survived, A needs a majority from
each list. If it vanished, A can campaign with the old list alone.
That's why the [write model][membership-write] needs the host to encode
the planned voters and recover complete records.

That leaves us with a funny situation. Two machines can agree on every
byte either one calls committed, and still disagree on who gets to vote.

## Draw a line after the last commit

```text
known to the proof       | might survive a failed write
old ... data ... data    | joint
old ... data ... joint   | final
```

How many pending configuration records can sit on the right? Try to
put `final` next to `joint` in the first row. To write `final`, the
leader must first commit the outstanding log. That moves `joint` to
the left. We can have at most one pending configuration.

[MembershipDrain][membership-drain] tracks this line. The proof can
remember it across restart even when a replica has to relearn commit.

Now give A and B different plans for the new machines. If they start
from the same committed prefix, both plans still need the old majority
to enter joint consensus. If they start from the same joint list, both
ways out need the new majority. [MembershipCampaign][membership-campaign]
compares the cuts on either side of that one pending change.

What if A has compacted its log since then?
[MembershipOverlap][membership-overlap] extends the comparison across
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

Try `--competing` to [crash during two competing changes](/compat/braft/simulation).
The simulator also records what clients asked for and what they got
back. Even if the voters sort themselves out, [can we explain every
answer](./client-history.md)?

[membership-write]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Membership/MembershipWrite.lean
[membership-drain]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Membership/MembershipDrain.lean
[membership-campaign]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Membership/MembershipCampaign.lean
[membership-overlap]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Membership/MembershipOverlap.lean
[membership-log]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Membership/MembershipLog.lean
[membership-storage]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Membership/MembershipStorage.lean
[membership-commit]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Membership/MembershipCommit.lean
