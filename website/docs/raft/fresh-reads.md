---
slug: /explanation/fresh-reads
sidebar_label: Fresh quorum proofs
---

# A reply from yesterday arrived today

Alice calls the Registry at noon to check the name in file 1042. A
minute later the leader gets a successful append reply from the ferry
office. Counting the leader itself, that's two out of three.

Can the leader answer Alice? Turn the envelope over. Check the postmark:

```text
11:58   leader queues request #41
11:59   follower accepts it
12:00   client asks to read
12:01   reply #41 finally arrives
```

The ferry office had a whole minute to help elect someone else before
Alice called. The new leader could already have confirmed Bob's change
to Shirley. To rule out that election, you're going to need request #42.

## Draw a fence at 41

When the read starts, [ReadFlightScores][read-flight-scores] draws a
line after the last request the driver issued. Here that's #41. Only
a successful reply to a later request can lift a peer's score past the
line. Even if #41 arrives after #42, it can't undo #42. The host has
to pair each reply with its own ticket for this trick to work.

Now suppose #42 succeeds and the leader has its fresh quorum. Could a
higher-term leader already have won when Alice asked? The election and
our read would have a voter in common. That voter would have to accept
an older term after voting in a newer one.
[Read.lean][read] rules that out. [ReadContacts][read-contacts] follows
the durable vote through crashes and interrupted appends.

## The answer lives on the other side of apply

We know the leader was still in charge when Alice asked. What if Bob's
change to Shirley had already committed and the application still had
Steve on the screen?

[ReadQuorum][read-quorum] checks the driver, term, and configuration.
The leader must have applied its opening barrier. That commit in its
own term covers older leaders' commits. To include later edits like
Bob's, wait for apply through at least the commit index captured at the
start of the round.

What if apply has already gone further? [ReadIndex][read-index] places
the observation at invocation or at the first commit through the index
the application actually saw. That's how a concurrent write can show up
in the answer.

## Even after the voters change?

If the configuration changes **during** the round, start again. What if
the change finished before Alice called? We need to connect two facts:
how far the application has read and which voters count for this round.

[ChangingApplication][changing-apply] follows the apply cursor through
replay. [ChangingReadQuorum][changing-read-quorum] recovers the same
voters under a stable fence even when its native index names a snapshot base.
`Changing.checked_local_read` puts the sampled value in `ReadInHistory`.
[ChangingClients][changing-clients] can schedule it alongside writes.

The host still has to [read at that cursor on the same worker](../reference/reads.md).
We still owe Alice a round trip. Could we ever use #41? Only if we
had some other way to rule out an election, such as [a promise to wait](./leases.md).

## Which list did A read?

A has applied the joint entry and written the final list. An operator
[asks who can vote](../reference/reads.md#who-can-vote-now). Start with
[MembershipRead][membership-read]. How far must A have applied before
it can answer?

`checked_read_floor` shows that a fresh quorum round covers everything
committed when the operator asked. `barrier_read_floor` gets the same
result from a new no-op that A has applied. In either case,
`read_prefix_after_floor` finds a point during the call when the
committed log through A's cursor matches the entries A read.

`membership_read` recovers the voters through that cursor. If a snapshot
covers the last change, the answer uses the snapshot index. The proof
assumes the host decodes each entry, saves the right voters in the image
and keeps the cached list in sync with the log. The leader's catch-up
target can change locally. It carries no quorum guarantee.

What if Alice changes the voters after A answers? Follow the index from
this read to [Bob's request to add D](./changing-voters.md#can-bob-still-add-d).

[membership-read]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Read/MembershipRead.lean
[read-flight-scores]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Read/ReadFlightScores.lean
[read]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/Read.lean
[read-contacts]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Read/ReadContacts.lean
[read-quorum]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Read/ReadQuorum.lean
[read-index]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Read/ReadIndex.lean
[changing-apply]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Application/ChangingApplication.lean
[changing-read-quorum]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Read/ChangingReadQuorum.lean
[changing-clients]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Client/ChangingClients.lean
