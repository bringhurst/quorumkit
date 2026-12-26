---
sidebar_label: ABD
slug: /abd
description: Run a read that writes back and check why the next reader cannot see an older name.
---

# Why does Bo have to write anything?

Bo wants to know the name on a sign. The cashier hands him a paintbrush.

We have three copies of that sign, one at each door of the shop.
Yesterday all three said *Moon*. This morning Ada reached A with a can
of paint before the shop lost power.

| A | B | C |
| --- | --- | --- |
| 1, Steve | 0, Moon | 0, Moon |

Bo opens A and B. Which name should he tell the astronomers? What
will they see if they check B and C after Bo walks home?

## Try both trips

Run this from the repository root with [Lean installed](../how-to/build-and-test.md).

```sh
lake build QuorumKit.ABD QuorumKit.ABD.History HistoryTests.Sign
lake env lean lean/examples/abd/Sign.lean
```

```text
some ("Steve", "Moon", "Steve")
```

The [example][example] runs two versions of the morning. Both start
with Bo seeing *Steve*. The middle answer comes from letting Bo leave
right away. The last comes from handing Bo that paintbrush.

In [ABD][abd], named after Attiya, Bar-Noy and Dolev, one writer gives
each new name a higher number. The reader asks a majority, picks the
pair with the highest number and sends it back out. We call this second
trip **write-back**. Wait for a majority to confirm they have that
number or higher. Now Bo can leave.

B has Steve. C can still have Moon. Every pair of doors includes at
least one of A and B. Follow the [server rule][server] if Ada has
already written *Shirley* at number 2 when B gets Bo's message. What
number should B keep? Can it still answer Bo?

## Keep the names in C

Give each reply a row in a table, indexed by the sender. Door C has
Steve. Bo sends Lean the tag and peer number for each answer. Which
row does he get back?

```sh
cmake -S tests -B build/register
cmake --build build/register --target abd_c
ctest --test-dir build/register -R '^abd_c$' --output-on-failure
```

[ReadSign][c-example] links `QuorumKit::AbdC`. It asks B and C for the
name. Follow `quorumkit_abd_select` in [the header][c-api]. A result of
`QUORUMKIT_ABD_INCOMPLETE` means Bo still needs replies. On success,
`source` names C, peer 2, even though C sent the second of two replies.
The [lookup proof][lookup] checks that Bo can copy just that row.

The host owns the table. It gives each call a fresh sequence number,
checks the sender and keeps the initial value and writer policy fixed.
Reserve counters and sequence numbers on disk before sending. The last
usable number is `INT64_MAX`. Stop on exhaustion or conflicting bytes
for one tag. Only count a reply after its server has saved the pair
or a newer one.

## Read B and C in Rust

Give [the Rust shop](https://github.com/bringhurst/quorumkit/tree/master/api/rust)
the same two replies. Run this from a clean checkout with Rust and the
[installed SDK](../how-to/package.md). Set `CMAKE_PREFIX_PATH` to the
install directory.

```sh
./api/rust/test.sh "$CMAKE_PREFIX_PATH/lib"
```

Look for `Bo: Steve`. The host calls `Group::select` twice. The first
call returns `Ok(None)`. The second names peer 2. Try passing B's reply
twice. What does `Err(Error::Invalid)` tell you about the query?

[Restart the writer in Rust](./rust.md) to see how Bo can find Steve
after Ada loses her receipt.

## Can a one-door shop reply right away?

Pull the plug just as A saves Steve. Does the next read find Moon
or Steve? Run both cuts through the [C register][c-register].

```sh
cmake --build build/register --target abd_peer
ctest --test-dir build/register -R '^abd_peer$' --output-on-failure
```

Look at `Cut` in [the caller][c-peer]. The [Lean peer][peer] finishes
this write in one step. `quorumkit_abd_begin_write` gives the host a
new [disk image][record]. The receipt stays inside the handle.

Save each nonzero generation on stable storage, then call
`quorumkit_abd_release` once to get the packets and any answer. A
zero generation skips the save. Authenticate each sender before
`quorumkit_abd_receive`. Keep the handle on the thread that opened it.

If a save fails, close the handle. Reopen from the latest complete
image. In `Cut(false)` the disk still says Moon. In `Cut(true)` it says
Steve. Neither caller took home a receipt. Follow [the proof][lookup]
from `start_image` to `deliver_image` to see which bytes the host gets.

## Can Bo finish an interrupted write in C?

Turn off B and C. Ada writes Steve at A. Give her 100 milliseconds.
What will Bo read if the whole shop loses power before Ada gets a
receipt?

```sh
cmake --build build/register --target abd_simulation
ctest --test-dir build/register -R '^abd_simulation$' --output-on-failure
```

Follow `InterruptedWrite` in [the C shop](https://github.com/bringhurst/quorumkit/blob/master/tests/c/abd/simulation.c).
`quorumkit_abd_sim_begin_write` returns a call number. Pass it to
`quorumkit_abd_sim_wait`. The clock advances as packets arrive. Each
trip takes 1 to 14 virtual milliseconds in each direction. With two
peers down, Ada gets `QUORUMKIT_ABD_INCOMPLETE`. She can wait again
on the same call. Starting another write would get `QUORUMKIT_ABD_BUSY`.

Crash A. The call number dies with it. Bring A and B back on their
original disks. Bo reads Steve and paints B. Now switch off A and
bring C back. Which name does Charlie find through B and C?

Link `QuorumKit::AbdSimulation` for [these calls](https://github.com/bringhurst/quorumkit/blob/master/api/c/include/quorumkit/abd/simulation.h).
Every door runs the same [Lean peer][peer]. The simulator owns the
clock, packet delays and in-memory disks. It retries the waiting
request once when the network empties. A crash leaves packets in
flight. The simulator drops packets to offline peers and any packet
that would put more than 64 MiB on the wire. Close the simulation to
discard the disks. Use the same seed and calls to repeat the run.

## Lose every packet from Ada

Where did Charlie get Steve? Run [the C++ sign][sign] with the
[installed SDK](../how-to/package.md). Set `CMAKE_PREFIX_PATH` to the
install directory.

```sh
cmake -S api/cpp/examples/abd -B build/doors
cmake --build build/doors
./build/doors/sign
```

```text
Receipts for Ada: 0
Bo: Steve
Charlie: Steve
```

The example keeps three disks in memory. Shut down A after its local
save. Drop all of Ada's packets. Reopen A for Bo's read through B and A.
Now shut down A again. Charlie can reach only C and B. Look at the two
`Deliver` calls after `copy` in `Read`. Which door has to remember Steve
when Bo goes home?

[Run the same power cut in Python](./python.md). Change the order of
restarts and give Ada another chance to collect her receipt.

## What if B changes the name before replying?

Bo picks Steve from C's reply. B saves Steve, then gets another order
for Shirley. What happens if B replies with Shirley's tag? Give the
[Python shop](https://github.com/bringhurst/quorumkit/tree/master/api/python)
the same [installed SDK](../how-to/package.md). Run this with Python
3.11 or later, `venv` and pip.

```sh
./api/python/test.sh "$CMAKE_PREFIX_PATH/lib"
```

Look for `Bo: Steve`. Find `tag, name = doors[source]` in
[the example](https://github.com/bringhurst/quorumkit/blob/master/api/python/examples/sign.py).
Bo keeps that pair through the second trip. `Group.acknowledged` asks
whether B and C have saved that tag or a later one. Give B the initial
tag in its answer. Why does that raise `ValueError`?

## Can Rust reopen a sign last used by C?

A acknowledges B's second write. B shuts down before the reply arrives.
Reopen B in Rust and start a third write. Can the old reply finish it?

Build and move the [Java SDK](https://github.com/bringhurst/quorumkit/tree/master/api/java#can-the-shop-move-to-another-machine).
Keep `shop` from that example. From the repository root, with Python 3.11
or later, `venv`, pip and Rust 1.85 or later, run:

```sh
./tests/interop/abd/test.sh "$shop/sdk"
```

```text
Python -> C++ -> C -> Rust -> Java -> Python: tag (5, 1)
```

Follow [the Rust writer](https://github.com/bringhurst/quorumkit/blob/master/tests/interop/abd/write.rs).
A's acknowledgment names request `(1, 2)`. B still needs a reply for
`(1, 3)`. It retries the same copy of all 65,536 bytes. Java delivers
that copy to A, reads it back and starts a write of zero bytes.
What will Python read after the last restart?

[The test](https://github.com/bringhurst/quorumkit/blob/master/tests/interop/abd/handoff.py)
checks both disk images and the packet left at each handoff. It closes
one host before opening the next. For a power cut during a save, try
[the two cuts in C](#can-a-one-door-shop-reply-right-away).

## Take a door offline in C++

What if Bo loses power after painting B? Open [the interrupted read][reader].
The line `deliver copy 1 fromA` takes A's answer from step `fromA` and
delivers it to peer 1. Bo's [register] saves Steve in B's local image.
We keep the packets that Bo would have sent in step `copy`. Try stopping
Bo before that line. Where can Charlie find Steve now?

```sh
cmake -S tests -B build/sign
cmake --build build/sign --target abd_schedule
./build/sign/abd_schedule --replay tests/simulation/abd/interrupted-reader.case
./build/sign/abd_schedule --replay tests/simulation/abd/power-cuts.case
./build/sign/abd_schedule --fanout
```

Each [schedule] drives the C++ peer and checks the resulting calls and
replies with the [customer's checker][checker]. Repeat a `deliver` line
with a new step name to deliver a duplicate. Omit a delivery to lose the
packet. The [minority][minority] tries both. `--fanout` checks the last
reply needed at 2, 3, 4, 5 and 64 peers.

Link `QuorumKit::Abd`. Use `Register::Create` with an empty store. Each
peer needs its own store. Use one thread from open to close. `BeginWrite`
accepts up to 65,536 bytes from an eligible writer. `BeginRead` works
at any peer. Keep serving incoming packets with `Receive` while a local
call waits. Only `Step.completed` carries a result. It can arrive in the
first step at a one-peer shop.

A retry resends the outstanding request to peers that haven't answered.
Save the entire new image and generation atomically before returning
from `Store::Save`. On error, throw and discard the handle. Use
`Register::Reopen` with the latest durable image. The host must stop a
peer that has lost its disk or fallen back to an older generation.

In [the power cuts][cuts], compare a failure just before a save with
one just after. The second spends a request number even if the client
never sees a receipt. A write with a lost reply can still take effect.
Starting another write gives the shop a new order.

## Give every door a paintbrush

What happens if both cashiers see zero? Set the writer field to
`std::nullopt` at every peer when creating a new group.

```cpp
quorumkit::abd::Options options{"shared-sign", 1, 3, std::nullopt, "Moon"};
auto bo = quorumkit::abd::Register::Create(options, disk);
auto query = bo.BeginWrite("Shirley");
```

Bo reserves a request number and asks a majority. He chooses a counter
above the largest answer and his own last reservation. He saves that
counter and his local copy together before sending any copies. Each
member owns a separate sequence of counters. Keep one live owner of
each identity. Use a fresh group name when changing the writer policy.

```sh
./build/sign/abd_schedule --race
./build/sign/abd_schedule --replay tests/simulation/abd/two-writers.case
./build/sign/abd_schedule --replay tests/simulation/abd/reserved-write.case
```

`--race` gives Ada and Bo the same two starting counters. Deliver their
four copies in any order, then deliver the four acknowledgments in any
order. In all 576 runs both writers get one receipt each. Restart both.
Charlie sees Shirley because `(1, 1)` comes after `(1, 0)`.

In [the lost reply][race], Bo gets one remote copy through and goes
offline. Charlie can finish the write. In [the power cut][reserve],
Bo stops just after saving the counter. Find the next number he uses.
Why does Charlie need number three on his very first write?

## Put the day back in order

A **register** acts like one variable that readers and writers share.
[Linearizability][spec] asks us to tell the story as if each operation
happened once in a single order. When one call finishes before another
starts, the story has to put them in that order too.

Ada never got an answer. We can include her pending write to explain
Bo's read of Steve. Try explaining a later read of Moon. Where can we
put the write that makes that possible?

[The broken history][broken] proves there's nowhere to put it. Now
open [the execution with write-back][working]. Here's how the proof
accounts for both Ada and Bo.

1. [Follow the paint][disk]. A new name comes from the writer. A copy
   comes from an earlier disk. Go back far enough and we reach the
   reservation that gave the name its number.
2. [Find a shared door][read]. A later query reaches a server that
   acknowledged the earlier operation. The number on its disk can only
   go up. The query picks at least that number.
3. [Give each call a place][order]. Put the writes in number order.
   Put Bo's read just after the write of Steve. Put readers of the
   same tag in the order they got their answers. Break a tie by start time.
4. [Check the account][proof]. A later read can see the same number.
   A later write must take a higher one. The order respects real time
   and explains the name on every completed read.

## What if Bo can write too?

Both writers ask the doors for the largest tag. Both see zero. Ada
writes *Steve* with `(1, 0)`. Bo writes *Shirley* with `(1, 1)`. Let
Bo get his receipt first. What does Charlie read after Ada gets hers?

```sh
lake build HistoryTests.Writers
```

[Follow the race][writers]. At event five, C has already saved Shirley.
It can still acknowledge Ada's request for Steve. Both calls finish.
Charlie's query reaches A and C. Both tags have counter one. The second
part is the writer number, so Charlie copies **Shirley**.

The [writer rule][client] takes the larger of the highest counter it
saw and its own last reservation, then adds one. Why save the local
counter too? An earlier packet from this writer can still be on the
way. A restart must never give that number a second meaning.

The [reservation proof][disk] uses the writer number to find a single
durable counter. The [real-time proof][proof] uses the shared door again.
If Bo had started after Ada finished, his query would have found at
least her tag. He would have needed counter two or higher. See
[Lynch and Shvartsman, §§4.1–4.2][mw].

## Can a late reply finish a new read?

Bo starts request one, copies Steve and loses power. He starts a new
read. Now C's acknowledgment for request one arrives. Can Bo go home?

```sh
lake build HistoryTests.SignSteps
```

Follow `interrupted` in [the test][steps]. Reopening B clears the
pending call. The [peer][peer] takes request two from the number Bo
saved on disk. C's old reply leaves the new query alone.

Try the one-door shop at the end of the test. The answer can come
back in the first step. [The proof][start] checks that even this step
has a fresh request number in the next generation. The host must save
that generation before handing over the answer.

## Can Bo save a trip?

A and B both show *Steve* at `(7, 0)`. In a shop with three doors,
what would Bo learn by sending the same pair back to A and B?
Both disks already have it. The two reports can stand in for the two
write-back replies.

Try the [short read][short] in Lean. Count only reports for the current
request with the exact tag and value Bo selected. Check those doors
against the **propagation** threshold. If they fall short, take the
usual second trip. The [proof][copies] finds the disk and time behind
each report. This gives the same `Queried` and `Saved` evidence used by
`Trace.linearizable`.

Now use five doors. Query two and copy to four. A and B have Steve.
C, D and E still have Moon. If Bo returned Steve on two matching
answers, Charlie could ask C and D and go home with Moon. There are
30 such disjoint pairs of pairs. Four copies rule them all out.
[Change the thresholds][broken] and run `lake build HistoryTests.ABD`.

This experiment runs in Lean and the small model below. The C++ and
Java readers take both trips.

## What does the theorem assume?

`QuorumKit.ABD.History.Trace.linearizable` covers finite client histories
of one fixed register with a fixed writer policy. Calls by one client run in order.
After a crash a client with an outstanding request starts a fresh session.
Each reservation survives a restart. A server keeps its last complete
image. Each report and acknowledgment describes a real observation during
the call. The proof allows old copies to arrive late.

The proof uses no clock. The two-trip reader needs replies from enough
servers on each trip. A sole writer needs one trip. Each writer
in the multi-writer model needs two.
With a majority reachable, working disks and eventual delivery of retries
and replies, even a server that has moved on to Shirley can help Bo finish.
A partition can leave him waiting.

## Find the shortest bad morning

How many messages does it take to catch the missing write-back? Try
[this small model][model]. A server can read its disk now and send an
answer that reaches the customer several steps later.

```sh
cmake -S tests -B build/sign
cmake --build build/sign --target abd_history abd_explore
ctest --test-dir build/sign -V -R '^abd_(history|explore)$'
```

In `sign`, the first event puts Steve on any one of three disks and
stops the writer. Bo starts a read. Charlie starts his when Bo finishes.
In `race`, two writers start together. Each asks a majority and adds
one to the highest counter it sees. Its own number breaks ties. Charlie
reads after both finish.

Each phase sends once to each server. A step delivers one request or
one reply. Two replies end the phase. Late queries and replies have no
effect and leave the model. Late copies can still change a disk. Each
of the three clients has room for one message per server. There are no
timers, retries, duplicates or further failures in these runs. The
`matching` runs let readers finish on two identical reports.

| Run | States | Steps explored | Greatest depth | Final states | Cutoffs |
| --- | ---: | ---: | ---: | ---: | ---: |
| `sign` | 1,191 | 3,480 | 19 | 5 | 0 |
| `matching-sign` | 492 | 1,326 | 18 | 5 | 0 |
| `race` | 10,010 | 39,438 | 27 | 6 | 0 |
| `matching-race` | 10,082 | 39,564 | 26 | 6 | 0 |

The [search][search] visits states in order of distance from the start.
It compares complete states. Hitting the limit of 250,000 states makes
the run incomplete and fails the test. These counts cover the two
schedules above with every possible delivery order in the model.

Look for `skip-copy` in the output. After the first event, four deliveries
let Bo read Steve and four more let Charlie read Moon. That's a shortest
counterexample in this graph. `duplicate-ack` lets each reader count one
reply twice. `reuse-tag` lets both writers give different names the same
number. Each test checks for its own failure.

The [customer's checker][checker] sees calls and replies. It tries each
legal next call on one variable, remembering the set of calls it has
placed and the current name. It can include a write that lost its reply.
A rejected write has no effect. The result gives an order or the first
prefix with no explanation. The race also checks that Charlie read the
higher tag. That extra check needs the protocol's view of the disks.

Now [try a drawing](../paxos/index.md). What changes when Bo and Ada each
want to pick a winner that nobody else can replace?

[abd]: https://groups.csail.mit.edu/tds/papers/Attiya/JACM95.pdf
[sign]: https://github.com/bringhurst/quorumkit/blob/master/api/cpp/examples/abd/sign.cpp
[register]: https://github.com/bringhurst/quorumkit/blob/master/api/cpp/include/quorumkit/abd/register.hpp
[schedule]: https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/abd/schedule.cpp
[race]: https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/abd/two-writers.case
[reserve]: https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/abd/reserved-write.case
[reader]: https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/abd/interrupted-reader.case
[cuts]: https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/abd/power-cuts.case
[minority]: https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/abd/minority.case
[model]: https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/abd/explore.cpp
[search]: https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/support/explore.hpp
[checker]: https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/abd/history.hpp
[example]: https://github.com/bringhurst/quorumkit/blob/master/lean/examples/abd/Sign.lean
[server]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ABD/Server.lean
[c-example]: https://github.com/bringhurst/quorumkit/blob/master/tests/c/abd/sign.c
[c-api]: https://github.com/bringhurst/quorumkit/blob/master/api/c/include/quorumkit/abd.h
[c-register]: https://github.com/bringhurst/quorumkit/blob/master/api/c/include/quorumkit/abd/register.h
[c-peer]: https://github.com/bringhurst/quorumkit/blob/master/tests/c/abd/peer.c
[record]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ABD/Records.lean
[lookup]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ABD/History/Native.lean
[spec]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Specification/AtomicRegister.lean
[broken]: https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/ABD.lean
[working]: https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/Sign.lean
[writers]: https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/Writers.lean
[client]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ABD/Client.lean
[short]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ABD/Copies.lean
[copies]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ABD/History/Copies.lean
[mw]: https://groups.csail.mit.edu/tds/papers/Lynch/FTCS97.pdf
[disk]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ABD/History/Disk.lean
[steps]: https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/SignSteps.lean
[peer]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ABD/Replica.lean
[start]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ABD/History/Replica.lean
[read]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ABD/History/Read.lean
[order]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ABD/History/Order.lean
[proof]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ABD/History/Linearizability.lean
