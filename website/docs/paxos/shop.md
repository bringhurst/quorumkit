---
sidebar_label: Lose a reply in C++
description: Crash a Multi-Paxos leader between a vote and its reply, then replay a whole schedule of failures.
---

# Did the Moon change its name?

A takes Ada's dollar and writes *Steve* in slot 1. B writes it down too.
Before B's reply gets back, A loses power. C never even saw the order.

Which name will C put on the sign?

[Install the SDK](../how-to/build-and-test.md#install-the-library), then
run this from the repository root:

```sh
cmake -S examples/paxos -B build/shop -DCMAKE_PREFIX_PATH="$HOME/.local/quorumkit"
cmake --build build/shop
./build/shop/shop
```

```text
Receipts at A: 0
Slot 1: Steve
```

Open [shop.cpp][shop]. The three cashiers are peers 0, 1 and 2. The
numbers in `{3, 2, 2}` mean three peers, two promises and two votes.
A counts its own promise and vote. One reply from B completes each phase.

The example gives each peer a string for a disk and lets us choose the
packets to deliver. When A goes out of scope, its disk survives. We can
leave that disk on the shelf. C asks B for a promise. B reports Steve.
C asks B to accept Steve again under C's ballot. [Why is that safe?](./index.md)

Try removing the call to `b.Receive` just after `a.Submit`. Only A ever
wrote Steve. C and B find an empty slot. `result.ready.at(0)` is now
out of reach. Look for the first missing packet in `To`.

## Run a peer

Link `QuorumKit::Paxos`. The [driver header][driver] describes one
peer. Give the group a fresh name. Keep the membership and quorum sizes
fixed for its lifetime. Use one platform thread per event loop and one
writer per store.

- `Prepare()` starts a fresh ballot. `GetStatus().phase` becomes
  `Phase::kLeader` after enough promises arrive. Keep one proposer active
  long enough to finish a ballot.
- `Submit(command)` assigns `Step.submitted`. Match the slot and the
  order number in `Step.ready` before sending a receipt. You can submit
  another order while the first one is in flight.
- Send each `Step.outgoing` packet to `packet.to`. At the destination,
  call `Receive(sender, packet.bytes)` with the authenticated sender.
  A host must trust peers to follow the protocol.
- Run every `Step.ready` in order, including results from `Prepare` and
  `Receive`. A missing command means a no-op. An empty string is a real
  command. On restart, begin at the initial application state.
- Call `Retry()` when the host's timer expires. A leader repeats accepts
  and decisions. A proposer waiting for promises tries a higher ballot.
  A follower waits for a packet or a call to `Prepare()`.

The save callback must replace the entire image atomically and wait for
it to reach stable storage. Throw on error. Discard the driver and reopen
with the last complete image. Starting with no image is safe only for a
new peer. Every write copies the current image. A prepare reply can carry
the entire log. Keep the experiment small. The driver accepts 65,536 slots.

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
the old image survives or the new image survives. Give each packet its
own delivery time. Leave old packets in flight across a crash.

```sh
cmake -S tests -B build/paxos
cmake --build build/paxos --target paxos_simulation
./build/paxos/paxos_simulation 42 --record drawing.replay --trace
./build/paxos/paxos_simulation --replay drawing.replay --trace
```

The [simulator] runs five groups from empty disks. The first uses one
peer. The last needs all five promises and just one vote. In each run,
find `cut after write`. The next event restarts a peer with a promise it
may never have sent.

The [test's vote history][oracle] counts the disks that saved each vote.
A [second reader][reference] decodes the disk and the votes in each
promise. It checks that a promise describes the disk at the time the
peer made it. After a takeover, which order must the new owner propose
in slot 1? Check the highest vote among the first distinct promises.
Keep the old votes in the test even after the disks change.

The test checks every choice, including the ones no peer learned about.
At `heal`, new failures stop. We let old packets finish, restart everyone,
prepare one leader and check that the whole shop can take another order.

Open `drawing.replay`. Find `order 6f7264657231`. That's the first
customer's request, `order1`, in hex. The next `image` line predicts
the bytes the driver will try to save. Change one digit in the order
and replay the file. Which prediction fails first?

Each seeded test records a [journal] and runs it again in memory.
The workload, network and disks each draw from their own stream.
Playback takes every choice from the file. It checks each event, packet,
slot assignment, application result and disk write as it happens. You
can try a different build. The first mismatch gives you the line and
column to inspect.

The header names the revision at CMake configuration time. Keep the
checkout with the file. On failure the test saves `paxos-SEED.replay`
and prints the replay command. The journal contains synthetic orders
and whole disk images. Use it only with test data.
## Which events do we need?

A failure after 350 steps can come down to two messages. Try it with
[a broken till][till] that prints before it saves. The first and last
commands that run the till should fail with `Printed before saving`.

```sh
cmake --build build/paxos --target paxos_reduction_test
./build/paxos/paxos_reduction_test 42 --record early.replay
./build/paxos/paxos_reduction_test --minimize early.replay
./build/paxos/paxos_reduction_test --replay early.replay.min.replay
```

Use `--minimize FILE` on the simulator when a driver check fails. It
keeps the original file. The [reducer] removes groups of workload ticks,
then single ticks. It tries empty orders too. Each attempt regenerates
the outgoing packets and disk images. Only a run that reaches the same
failed check can replace the previous candidate. The result can still
contain unnecessary events.

[Here's what else matters for a replay](../explanation/testing-architecture.md#what-do-i-need-for-a-replay).

[till]: https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/paxos/reduction_test.cpp
[reducer]: https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/paxos/minimize.hpp

[shop]: https://github.com/bringhurst/quorumkit/blob/master/examples/paxos/shop.cpp
[driver]: https://github.com/bringhurst/quorumkit/blob/master/cpp/include/quorumkit/paxos/driver.hpp
[c]: https://github.com/bringhurst/quorumkit/blob/master/c/include/quorumkit/paxos.h
[drawing]: https://github.com/bringhurst/quorumkit/blob/master/tests/c/paxos/drawing.c
[simulator]: https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/paxos/simulation.cpp
[oracle]: https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/paxos/oracle.hpp
[reference]: https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/paxos/reference.hpp
[journal]: https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/paxos/journal.hpp
