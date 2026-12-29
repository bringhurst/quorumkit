---
slug: /paxos/shop
sidebar_label: 'C and C++: Lose a reply'
description: Crash a Multi-Paxos leader between a vote and its reply, then replay a whole schedule of failures.
---

# Who saved Steve?

Alice has filed the correction for goose 1042. The north office A
writes *Steve* in slot 1 and sends the name to the front desk B. The
lights go out at A before B's reply gets back.

Alice has no receipt. The ferry office C has never heard of Steve.

Bob asks at the ferry office. Which name will he get?

[Install the SDK](../how-to/build-and-test.md#install-the-library), then
run this from the repository root:

```sh
cmake -S api/cpp/examples/paxos -B build/takeover -DCMAKE_PREFIX_PATH="$HOME/.local/quorumkit"
cmake --build build/takeover
./build/takeover/takeover
```

```text
Receipts at A: 0
Slot 1: Steve
Bob reads: Steve
```

Open [takeover.cpp][source]. The three desks are peers 0, 1 and 2. The
numbers in `{3, 2, 2}` mean three peers, two promises and two votes.
A counts its own promise and vote. One reply from B completes each phase.

The example gives each peer an in-memory disk and lets us choose the
packets to deliver. When A goes out of scope, its disk survives. We can
leave that disk on the shelf. C asks B for a promise. B reports Steve.
C asks B to accept Steve again under C's ballot. [Why is that safe?](./index.md)

Try removing the call to `b.Receive` just after `a.Submit`. Only A ever
wrote Steve. C and B find an empty slot. `result.ready.at(0)` is now
out of reach. Look for the first missing packet in `To`.

<span id="can-bo-trust-cs-sign" />

## Can Bob trust the ferry office?

C has recovered Steve. Another leader could already have accepted a
later correction. `BeginReadBarrier()` starts a vote in slot 2. Keep
`started_read`, the ticket for this call. It names the group, slot and
original ballot. In the example B votes and C applies the marker.
The file still says *Steve*.

Apply each `ready` entry in order. Only a `barrier` equal to Bob's ticket
can answer him. Read the state after applying through that entry. A
single voter can finish in the starting step. A new leader can also
recover the marker and finish the read. [Try taking away the reply][reads].

What if the new leader puts *Shirley* in slot 2? Bob's marker lost.
Start a fresh read or tell Bob the deadline passed. A local answer can
be stale. Discard the ticket on timeout or restart. `Retry()` repeats
the same vote. A new `BeginReadBarrier()` spends another slot.

## Run a peer

Link `QuorumKit::Paxos`. The [driver header][driver] describes one
peer. Give the group a fresh name. Keep the membership and voting policy
fixed for its lifetime. Use one platform thread per event loop and one
writer per store.

- `Prepare()` starts a fresh ballot. `GetStatus().phase` becomes
  `Phase::kLeader` after a prepare quorum and any checkpoint transfer.
  Keep one proposer active long enough to finish a ballot.
- `Submit(command)` assigns `Step.submitted`. Match the slot and the
  command bytes in `Step.ready` before sending a receipt. Include a
  request number to tell identical corrections apart. You can submit
  another request while the first one is in flight.
- Send each `Step.outgoing` packet to `packet.to`. At the destination,
  call `Receive(sender, packet.bytes)` with the authenticated sender.
  A host must trust peers to follow the protocol.
- Run every `Step.ready` in order, including results from `Prepare` and
  `Receive`. An empty string runs the application. A hole has neither
  a command nor a marker. A full log starts from the initial state on
  restart. [A checkpoint group](./power.md#can-bob-reuse-slot-one) restores
  the saved state first.
- Send a batch and check `Step.more`. While it's true, call `Retry()`
  for the next batch. Java callers use `step.more()` and `peer.retry()`.
- Call `Retry()` again when the host's timer expires. A leader repeats
  missing accepts and decisions. A proposer waiting for promises tries a higher
  ballot. During a transfer it asks for missing votes or checkpoint bytes.
  A follower can [ask a leader for a gap](./power.md#can-c-catch-up-without-an-election)
  with `CatchUp(peer)`.

What if B saves Steve and loses the reply? A sends the same accept
again. B checks its promise and looks up the slot. A matching ballot
and entry let B answer from the earlier save, even after restart.
A higher promise blocks that reply. Voting for Steve in the new ballot
takes a new save.

What if B loses its disk? A voter that starts over can forget a promise.
Keep B offline until you recover the latest published journal.

Open a `DirectoryJournal` on an empty private directory for B. Use a
`MemoryJournal` for a simulation. `Driver::Create(options, journal)`
checks that the journal is empty and saves the peer identity. Use it
once. After a crash or failed write, discard the driver and call
`Driver::Reopen(options, journal)`. Reopen checks the group, peer,
voting policy and format. Java uses `group.create` and `group.reopen`.

Keep the journal alive until the driver closes. Each [save](./power.md#which-file-should-b-trust)
publishes one new batch or a new base. A custom `Journal::Save` must
make the data and cursor durable before returning. Throw on error.
The driver stops and withholds every packet and receipt from that step.

## Can D run the drawing?

Return to the [two floors](./grid.md).
BE chose Alice for the Monday berth. A and B have closed. D asks C and F for promises and
adds its own. Three replies. Can D start a ballot?

```cpp
quorumkit::paxos::MemoryJournal disk;
const quorumkit::paxos::FamilyOptions downstairs{"berths", 3, 6, {7, 56}, {9, 18, 36}};
auto d = quorumkit::paxos::Driver::Create(downstairs, disk);
```

D needs a whole floor. The first list names ABC and DEF. Bit zero is
A. E completes DEF and tells D about Alice. The second list names the
three columns AD, BE and CF. C and F can now settle the drawing again.
D saves a local promise and vote too. Keep D's disk online even when
CF can do all the voting.

[Run the drawing][grid-driver] twice. On the second run, every desk that
voted for Alice has erased that vote. Look at the checkpoint E sends
to D. Where can Bob get a berth on the next crossing?

```sh
cmake -S tests -B build/paxos
cmake --build build/paxos --target paxos_grid
./build/paxos/paxos_grid
```

```text
Live owner: prepare=15 accept=37 both=13
Full log: Alice in 1, Bob in 2
Checkpoint: Alice in 1, Bob in 2
```

Use a fresh group. List 1 to 64 minimal sets per phase in increasing
mask order. Every prepare set must meet every accept set. The driver
freezes **all** first replies through the one that completes a row.
C's reply stays in the table. D waits for the last page from each
responder and checks every vote in those replies.

Keep the driver on one thread from open through close. `FamilyOptions`
uses `SetPaxos1` for full logs and `SetPaxos2` for checkpoint groups.
Every packet, base and batch carries both lists. Each list starts with
a four-byte length in masks. Each mask takes eight bytes. A peer drops
a packet from a group with different columns, even if the row and column
sizes match. Reopening such a disk fails.

[grid-driver]: https://github.com/bringhurst/quorumkit/blob/master/tests/cpp/paxos/grid.cpp

<span id="does-c-need-every-order-again" />

## Does C need every correction again?

A has heard from B and C about 297 decisions. C missed slots 100, 101
and 102. How many packets will A send? Run [the drawing][progress].

```sh
cmake -S tests -B build/paxos
cmake --build build/paxos --target paxos_progress
./build/paxos/paxos_progress
```

A sends three packets, all to C. C can acknowledge slot 102 before it
gets slot 101. That reply tells A which decision to repeat. It says
nothing about a vote or whether C has applied the command. Only a saved
vote counts toward the choice. Once A has enough votes, every other
peer needs the decision, including the voters that answered.

C now restarts. A has heard about every decision. C lost them all.
Call `CatchUp` twice for the 300 corrections. The first reply covers 256.
The next covers 44. A keeps the live decisions available until a
checkpoint closes those slots or another ballot takes over.

## How much space can one vote cost?

B reports a single vote at slot 65,536. What does C have to save?
One command and 65,535 no-ops. Run `paxos_limits` from [the tests][limits].
Watch C save one batch, send the first 256 slots and leave the rest
for `Retry()`. The next pass starts at the first missing slot. A higher
ballot cancels the pass. Keep draining the batches even on a network
with no loss. Here are the limits for a full log with count thresholds.

| Resource | Limit per group or peer |
| --- | --- |
| Group name | 1 to 255 bytes. Use nonblank UTF-8 with Java. |
| One entry | A hole, a command of 0 to 1,024 bytes or an eight-byte read marker. |
| Slots and local outstanding proposals | 65,536 each, starting at 1. Every slot can hold a full command. |
| One base | 68,485,473 bytes. Each vote needs up to 1,045 bytes. |
| One vote batch | 67,961,182 bytes. Each vote needs up to 1,037 bytes. |
| One segment | Up to 128 MiB and 65,536 batches. |
| One packet | 68,485,434 bytes for a full promise. An accept needs at most 1,347 bytes. |
| Prepare table | One row per distinct peer up to the prepare count. Each row can hold 65,536 votes. |
| Recovery or retry batch | Up to 256 slots and 1 MiB of slot traffic, counting each destination. |

A prepare can also send 63 requests. A full promise takes a packet
of its own. A new proposal can send one accept and one decision to each
other voter. Each missing slot costs a slot number and a 64-bit set of
peers in a separate map. The driver keeps a cursor between batches.
The host owns each returned batch and sets its queue limit.
These sizes count encoded bytes. Budget separately for maps, application
results and copies, including the Java bridge. Keep the experiment small.
A 64-row prepare table could hold 4 GiB of commands alone.

For checkpoint groups, allow `kMaxGenerationBytes` (76,874,336 bytes)
per base and `kMaxCheckpointPacketBytes` (268,137 bytes) per packet.
A [page of votes](./power.md#what-if-the-last-vote-is-on-page-three)
carries up to 256 entries. A peer pins one vote table at its promise.
Each accept or decision can take 259 extra bytes for the format name.
A batch can take 255 extra bytes. Its header already counts the length.
The same 1 MiB limit applies to slot traffic in a recovery or retry batch.
Each copy of the state takes up to 8 MiB. Budget for the saved state, a
pinned copy, a download and the state going to the application.

For named sets, add up to `kMaxFamilyOverhead` (1,019 bytes) per
packet, base or batch, including checkpoint transfers. A prepare can collect
all 64 replies before a row fills. The retry budget includes each copy
of the voting policy.

Each voter has room for 65,536 slots above its own cut. At cut 10 it can
vote through slot 65,546. A voter drops accepts and decisions beyond that
window. Save the applied prefix on each voter to keep up with new commands.
[A voter that missed three windows](./power.md#how-long-can-c-stay-away)
can start a takeover to fetch a checkpoint. The last absolute slot is
`kLastSlot` (2⁶³ − 1). It fits in a Java `long`.

Use the same build on every peer. Journal records and packets use tag 0
for a hole, 1 for a command and 2 for a marker. A peer rejects any other
tag or a command over the limit. Never clear an unreadable disk to get
a peer running.

## Can the voter still answer?

A has spent its last ballot. B asks A for a promise. Keep A running.
A can answer B even though it cannot start another ballot of its own.
Likewise, a full log can still deliver the last command.

| Call refused | C++ | Java |
| --- | --- | --- |
| Bad group or oversized command | `std::invalid_argument` | `IllegalArgumentException` |
| No higher local ballot | `BallotsExhausted` | `LimitException` with `limit() == Limit.BALLOTS` |
| No free slot | `LogFull` | `LimitException` with `limit() == Limit.SLOTS` |
| Another call after a failed save | `Stopped` | `StoppedException` |

Java's `Limit` lives inside `LimitException`. The first three refusals
come before a save. A failed save leaves the outcome unknown. The host
gets its store exception and no packets or receipts from the step.
Reopen the peer before trying again. The last save may have succeeded.

## Call the rules from C

Link `QuorumKit::PaxosC` and include [`quorumkit/paxos.h`][c]. The C
calls run the Lean rules. The host owns the ballots, messages, commands
and durable state. See [the C drawing][drawing] for a complete call site.

`quorumkit_paxos_select` takes one promise per responding peer for the
same ballot and slot. On success, `source` names the peer whose command
you must copy. If `source` equals the group size, the slot is free. Run
this check for each occupied slot when taking over a log.

## Replay a failure

What happens when B loses power during the write? Try both outcomes:
the old cursor survives or the new cursor survives. Give each packet its
own delivery time. Leave old packets in flight across a crash.

```sh
cmake -S tests -B build/paxos
cmake --build build/paxos --target paxos_simulation
./build/paxos/paxos_simulation 42 --record drawing.replay --trace
./build/paxos/paxos_simulation --replay drawing.replay --trace
```

The [simulator] runs six groups from empty disks. The first five use
counts, from a single peer to five promises and one vote. Find
`prepare sets 7 56 accept sets 9 18 36` for the six-peer grid. Look
for `cut after write`. The next event restarts a peer with a promise
it may never have sent.

Find `send 5` in the three-peer run. A sends `file-1` to C. Look
for `drop 5`. Who checks the contents of a packet that never arrives?

The [simulator] records the bytes, then calls [`Oracle::Sent`][oracle]
before it puts the packet on the network. A [second reader][reference]
decodes the packet and the journal without using the driver's codecs.
Follow the checks alongside [the proof](./agreement.md#what-did-we-prove):

| Packet | What the test looks for | Lean rule |
| --- | --- | --- |
| Prepare | The owner saved a promise for this ballot. | `Step.promise` |
| Promise | The votes match the disk when the voter promised. | `State.Genuine` |
| Accept | The owner saved this ballot, slot and value. | `Step.issue` |
| Accepted | The sender saved a vote at this ballot and slot. | `Step.accept` |
| Decision | The value matches the proposal. The owner's vote and the replies that arrived cover an accept quorum. | `Delivery.hear_mask` |

Only delivery puts a remote reply in the owner's table. A second
copy adds no voter. After a takeover, which command must the new owner
propose in slot 1? Check the highest vote among the first distinct
promises. Keep the old votes in the test even after the disks change.

On the grid, try three promises from ABD. Who's missing? C could
complete ABC. The checker waits until it sees an entire row. Now
let ABC save the command. Three votes still leave every column one
short. D's save completes AD. The command has won even if D loses power
before answering. Run `paxos_oracle` to try both mistakes.

The test checks every choice, including the ones no peer learned about.
Find a `read` event. Before the call the checker predicts a ticket from
that peer's disk. It also remembers the longest prefix anyone has already
applied. A marker that wins must come after that prefix, even if every
reply goes missing. Each `marker` event must name the ticket that won.
A hole and an empty command both fail this check.

At `heal`, new failures stop. We let old packets finish, restart everyone,
prepare one leader and check that all desks can take another correction
and finish a fresh read.

Open `drawing.replay`. Find `order 66696c652d31`. That's the first
applicant's request, `file-1`, in hex. The next `batch` line predicts
the bytes the driver will try to save. Change one digit in that line
and replay the file. Which prediction fails first?

Each seeded test records a [journal] and runs it again in memory.
The workload, network and disks each draw from their own stream.
Playback takes every choice from the file. It checks each event, packet,
slot assignment, application result and disk write as it happens. You
can try a different build. The first mismatch gives you the line and
column to inspect.

The header names the revision at CMake configuration time. Keep the
checkout with the file. On failure the test saves `paxos-SEED.replay`
and prints the replay command. The journal contains synthetic requests
and the bytes of each base and batch. Use it only with test data.

## Which events do we need?

A failure after 350 steps can come down to two messages. Try it with
[a faulty desk][desk] that prints before it saves. The first and last
commands that run the desk should fail with `Printed before saving`.

```sh
cmake --build build/paxos --target paxos_reduction_test
./build/paxos/paxos_reduction_test 42 --record early.replay
./build/paxos/paxos_reduction_test --minimize early.replay
./build/paxos/paxos_reduction_test --replay early.replay.min.replay
```

Use `--minimize FILE` on the simulator when a driver check fails. It
keeps the original file. The [reducer] removes groups of workload ticks,
then single ticks. It tries empty commands too. Each attempt regenerates
the outgoing packets and journal updates. Only a run that reaches the same
failed check can replace the previous candidate. The result can still
contain unnecessary events.

[Here's what else matters for a replay](../explanation/testing-architecture.md#what-do-i-need-for-a-replay).

[desk]: https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/paxos/reduction_test.cpp
[reducer]: https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/paxos/minimize.hpp

[source]: https://github.com/bringhurst/quorumkit/blob/master/api/cpp/examples/paxos/takeover.cpp
[driver]: https://github.com/bringhurst/quorumkit/blob/master/api/cpp/include/quorumkit/paxos/driver.hpp
[progress]: https://github.com/bringhurst/quorumkit/blob/master/tests/cpp/paxos/progress.cpp
[limits]: https://github.com/bringhurst/quorumkit/blob/master/tests/cpp/paxos/limits.cpp
[reads]: https://github.com/bringhurst/quorumkit/blob/master/tests/cpp/paxos/read.cpp
[c]: https://github.com/bringhurst/quorumkit/blob/master/api/c/include/quorumkit/paxos.h
[drawing]: https://github.com/bringhurst/quorumkit/blob/master/tests/c/paxos/drawing.c
[simulator]: https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/paxos/simulation.cpp
[oracle]: https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/paxos/oracle.hpp
[reference]: https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/paxos/reference.hpp
[journal]: https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/paxos/journal.hpp
