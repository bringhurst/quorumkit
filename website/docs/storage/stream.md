---
sidebar_label: Lose the last ACK
description: Carry Bo's receipt across a reconnect and slow down a repair.
---

# Can Bo retry on a new connection?

Bo loses the reply. Close segment 7 and open a new connection. Bo can
present order 42 again. The shop saved the order and its original position
with the sale. [Read the result](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SegmentedLog/Orders.lean)
from the latest complete snapshot. Reuse of the number for a different
payload is a conflict. A stream sequence alone leaves Bo's outcome unknown.

```sh
lake build QuorumKit.SegmentedLog.History HistoryTests.Stream
lake env lean --run lean/examples/segmented-log/Stream.lean
```

```text
order 42: segment 7, offset 0, sales 1
new connection without an order ID: unknown
fixed: 16 ticks, 72 bytes, peak backlog 2
adaptive: 12 ticks, 72 bytes, peak backlog 4
```

[The example](https://github.com/bringhurst/quorumkit/blob/master/lean/examples/segmented-log/Stream.lean)
then copies 24 three-byte records. The repair disk skips the third flush
of every four virtual ticks. Start with two records and six bytes. The
adaptive sender adds one record after each prompt flush up to six and
halves the window after a delay, down to one. Count the largest number
of records awaiting flush. The timing depends on this schedule.

## Can the third record still arrive?

Count complete records at send, receive, flush, ACK and publication.
A repair ACK names the first missing record on disk. Add its window
to the count and the byte offset there. [Keep the greater edge](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SegmentedLog/Stream.lean)
in each unit. No ACK can spend the same credit twice. A disk that
shrinks its offer still has to accept data already on the way.

[Try cutting the byte grant](https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/Stream.lean)
from five to three with record two in flight. Then restart before and
after the flush. The host authenticates the stream and generation, saves
the contiguous prefix and reopens the same sealed source. [The proof](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SegmentedLog/History/Stream.lean)
checks both credit edges and the order of all five cursors after each
event. Publication requires a separate decision from the directory.

## Who held the last slot?

```sh
lake env lean --run lean/examples/segmented-log/Stream.lean --policy > streams.case
python3 -B tests/simulation/storage/streams.py streams.case
```

A allows one stream. Clients older than version 2 always get in.
Their streams count when the next client asks. Connection 7 opens
streams 10 and 11. Disconnecting it closes both. Stream 12 can now
retry. A busy source can still have the requested data.

[Change the version on stream 11](https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/storage/test_streams.py).
The peak stays at two. The second admission now breaks the policy.
Record each request with its answer at the source. Start empty and
mark a lost event with `gap`. The observer checks just this shop's
admission policy for one recording generation.
