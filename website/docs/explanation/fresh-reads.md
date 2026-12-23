---
sidebar_label: Fresh quorum proofs
---

# A reply from yesterday arrived today

At noon a client asks for a read. A successful reply arrives at 12:01.
Is it fresh?

```text
11:58   leader queues request #41
11:59   follower accepts it
12:00   client asks to read
12:01   reply #41 finally arrives
```

The follower had a whole minute to elect someone else before the client
asked. You're going to need request #42.

## Draw a fence at 41

[ReadFlightScores][read-flight-scores] records the last issued number
at the start of the round. Only a successful reply to a later request
can lift a peer's score past it. A tardy #41 can't erase #42 either.
The host has to pair each reply with its own ticket.

Why does this work? Suppose a higher-term leader had already won when
the client asked. The vote and contact quorums share a voter. That voter
would have to accept an older term after voting in a newer one.
[Read.lean][read] rules that out. [ReadContacts][read-contacts] follows
the durable vote through crashes and interrupted appends.

## The answer lives on the other side of apply

[ReadQuorum][read-quorum] checks the driver, term, and configuration.
The leader must have applied its opening barrier. Its own-term commit
covers older leaders' commits. Wait for apply through at least the commit
index captured at the start of the round.

What if apply has already gone further? [ReadIndex][read-index] places
the observation at invocation or at the first commit through the index
the application actually saw. That's how a concurrent write can show up
in the answer.

## Even after the voters change?

[ChangingApplication][changing-apply] follows the cursor through replay.
[ChangingReadQuorum][changing-read-quorum] recovers the same voters under
a stable fence even when its native index names a snapshot base.
`Changing.checked_local_read` puts the sampled value in `ReadInHistory`.
[ChangingClients][changing-clients] can schedule it alongside writes.

The host still has to read at that cursor on the same worker. Start a
new round if the configuration changes. [See the driver calls](../reference/reads.md).

[read-flight-scores]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Runtime/ReadFlightScores.lean
[read]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Read.lean
[read-contacts]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/ReadContacts.lean
[read-quorum]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Runtime/ReadQuorum.lean
[read-index]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/ReadIndex.lean
[changing-apply]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Runtime/ChangingApplication.lean
[changing-read-quorum]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Runtime/ChangingReadQuorum.lean
[changing-clients]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Runtime/ChangingClients.lean
