---
sidebar_label: Lose the last ACK
description: Recover Bob's saved result after a reconnect and slow down a repair.
---

# Can Bob retry on a new connection?

Take one request, number 42, for a copy of Steve's file. The writer
saves the fee in the first record of segment 7 at offset 24 in log 1.
Bob loses the reply and the connection. Close the segment. When Bob
reconnects, the new stream
starts counting from one again. How will the writer know he paid?

[Look up request 42](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SegmentedLog/Requests.lean)
in the latest complete snapshot. The same bytes give Bob the original
position. Different bytes yield a conflict. Try omitting the number.

```sh
lake build QuorumKit.SegmentedLog.History HistoryTests.Stream
lake env lean --run lean/examples/segmented-log/Stream.lean
```

```text
request 42: log 1, offset 24, charges 1
new connection without a request ID: unknown
equal fixed: 16 ticks, 72 bytes, peak 2 records, 6 bytes
equal adaptive: 12 ticks, 72 bytes, peak 4 records, 12 bytes
mixed fixed: 21 ticks, 72 bytes, peak 2 records, 5 bytes
mixed adaptive: 13 ticks, 72 bytes, peak 3 records, 9 bytes
```

[The example](https://github.com/bringhurst/quorumkit/blob/master/lean/examples/segmented-log/Stream.lean)
then copies 24 records. First give each record three bytes. Then
repeat a pattern of zero, five and four bytes. Both feeds have 72
payload bytes. Which one takes longer to flush?

The repair disk skips the third flush of every four virtual ticks.
Start with two records and six bytes. The adaptive sender adds one
record after each prompt flush up to six and halves the window after
a delay, down to one. Allow three bytes per record with a minimum of
five bytes so the largest record can always go through.

Run with `--flush` to see the shape, sender and tick, both credit
edges, the received and durable counts and the records and bytes
awaiting flush. Sample just before each flush. On the first mixed
tick an empty record and a five-byte record fill both record slots.
The remaining byte cannot carry the next four-byte record. The
[observer][observer] checks both limits on every tick.

[observer]: https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/storage/test_streams.py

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
mark a lost event with `gap`. The observer checks the source's admission
policy for one recording generation.

[Move the whole district](recordings.md). Can Bob still find his
payment when a second group takes over his key?
