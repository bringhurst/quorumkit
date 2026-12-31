---
sidebar_label: 'Proofs: Linearizability'
---

# Put the day back in order

The inspection board said Gale when the Registry opened. Here are all
three calls from that morning:

1. Alice tried to put up Steve. She never got an answer.
2. Bob read Steve and went home.
3. Carol came in after Bob left and read Gale.

You can put Alice's write anywhere in the day. You can even leave it
out. Can you make both readings right?

A **register** acts like one shared variable. [Linearizability][spec]
asks us to put the calls in a single order that explains every answer.
A call that finishes before another starts must go first. Bob's answer
puts Alice before him, and the clock puts Carol after him. Who put Gale
back on the board?

[The broken history][broken] proves there's nowhere to put it. Now
open [the execution with write-back][working]. Here's how the proof
accounts for both Alice and Bob.

1. [Follow the paint][disk]. A new name comes from the writer. A copy
   comes from an earlier disk. Go back far enough and we reach the
   reservation that gave the name its number.
2. [Find a shared door][read]. A later query reaches a server that
   acknowledged the earlier operation. The number on its disk can only
   go up. The query picks at least that number.
3. [Give each call a place][order]. Put the writes in number order.
   Put Bob's read just after the write of Steve. Put readers of the
   same tag in the order they got their answers. Break a tie by start time.
4. [Check the account][proof]. A later read can see the same number.
   A later write must take a higher one. The order respects real time
   and explains the name on every completed read.

## Can I check my own register?

Start with one recording of the sign. Record its initial value and
number the events as they happen. Keep a session ID, start position,
operation and any reply for each call. A missing reply leaves the call
pending. Start another session if that client resumes. Drop a refusal
only when you know the call had no effect.

Run the [C++ search](https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/abd/candidates.cpp)
and feed its candidate orders to the [Lean example](https://github.com/bringhurst/quorumkit/blob/master/lean/examples/history_checks/Register.lean):

```sh
./test.sh
lake env lean --run lean/examples/history_checks/Register.lean .lake/build/smoke-cmake/register.case
```

The first line puts Alice at start 1 before Bob at start 2. Bob reads
Steve at event 3. The order passes. Line two leaves Alice out. Bob now
has the first step, step 0. His answer fails there. Lines three through
six stop at event 5 when Carol reads Gale. Try every place for Alice
that keeps Bob before Carol. All four orders fail. Line seven changes
Carol's answer to Steve. The order `[1, 2, 4]` passes.

Each `register1` line gives the last event, initial bytes, calls,
order and expected result. Fields use `|`. Write bytes as decimal
numbers separated by commas. Use `-` for an empty value. A read ends
in `pending` or a reply position and bytes. A write gives the bytes
followed by `pending` or the reply position.

[The proof](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/HistoryChecks/Proofs/AtomicRegister.lean)
checks one order for the decoded calls. A failure rules out that order.
A search that stops early leaves the question open. A gap in collection
can hide a write. The caller must check collection and decoding before
drawing a conclusion about the register.

<span id="what-if-bo-can-write-too" />

## What if Bob can write too?

Both writers ask the doors for the largest tag. Both see zero. Alice
writes *Steve* with `(1, 0)`. Bob writes *Shirley* with `(1, 1)`. Let
Bob get his receipt first. What does Carol read after Alice gets hers?

```sh
lake build HistoryTests.Writers
```

[Follow the race][writers]. At event five, C has already saved Shirley.
It can still acknowledge Alice's request for Steve. Both calls finish.
Carol's query reaches A and C. Both tags have counter one. The second
part is the writer number, so Carol copies **Shirley**.

The [writer rule][client] takes the larger of the highest counter it
saw and its own last reservation, then adds one. Why save the local
counter too? An earlier packet from this writer can still be on the
way. A restart must never give that number a second meaning.

The [reservation proof][disk] uses the writer number to find a single
durable counter. The [real-time proof][proof] uses the shared door again.
If Bob had started after Alice finished, his query would have found at
least her tag. He would have needed counter two or higher. See
[Lynch and Shvartsman, §§4.1–4.2][mw].

## Can a late reply finish a new read?

Bob starts request one, copies Steve and loses power. He starts a new
read. Now C's acknowledgment for request one arrives. Can Bob go home?

```sh
lake build HistoryTests.SignSteps
```

Follow `interrupted` in [the test][steps]. Reopening B clears the
pending call. The [peer][peer] takes request two from the number Bob
saved on disk. C's old reply leaves the new query alone.

Try the one-door register at the end of the test. The answer can come
back in the first step. [The proof][start] checks that even this step
has a fresh request number in the next generation. The host must save
that generation before handing over the answer.

<span id="can-bo-save-a-trip" />

## Can Bob save a trip?

A and B both show *Steve* at `(7, 0)`. In a group with three doors,
what would Bob learn by sending the same pair back to A and B?
Both disks already have it. The two reports can stand in for the two
write-back replies.

Try the [short read][short] in Lean. Count only reports for the current
request with the exact tag and value Bob selected. Check those doors
against the **propagation** threshold. If they fall short, take the
usual second trip. The [proof][copies] finds the disk and time behind
each report. That gives `Trace.linearizable` the same two facts about
the disks, `Queried` and `Saved`.

Now use five doors. Query two and copy to four. A and B have Steve.
C, D and E still have Gale. If Bob returned Steve on two matching
answers, Carol could ask C and D and go home with Gale. There are
30 such disjoint pairs of pairs. Four copies rule them all out.
[Change the thresholds][broken] and run `lake build HistoryTests.ABD`.

This experiment runs in Lean and the small model below. The register API
takes both trips.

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
and replies, even a server that has moved on to Shirley can help Bob finish.
A partition can leave him waiting.

## What if B goes back to yesterday's disk?

A saves Steve and loses power before either copy leaves the office.
Bob reads through A and B. He gets Steve after both doors acknowledge
his write-back. A closes. Carol asks B and C. C has only Gale. Which
answer can B justify after a restart?

From the checkout root, use the [native build tools](../how-to/build-and-test.md)
to run the three C++ register peers on separate memory stores:

```sh
cmake -S tests -B build/sign
cmake --build build/sign --target abd_rollback
build/sign/abd_rollback
```

```text
one writer, latest B: Bob Steve, Carol Steve, legal order
all writers, latest B: Bob Steve, Carol Steve, legal order
one writer, old B: Bob Steve, Carol Gale, conflict at event 6
all writers, old B: Bob Steve, Carol Gale, conflict at event 6
```

The [host](https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/abd/rollback.cpp)
tries every short prefix of B's record. Reopen also rejects B's old bytes
paired with its new generation. Restore the whole old record and those
checks pass. Now both B and C have Gale. Carol's reply at event 6 has
no place in [a legal order][broken] after Bob read Steve. The history
checker sees just the calls and their outcomes.

B is the only door shared by the two majorities. The host must protect
its latest generation and bytes together. Leave B stopped if you cannot
establish which save came last. Each run exits with no disk files.

## Find the shortest bad morning

How many messages does it take to catch the missing write-back? Try
[this small model][model]. A server can read its disk now and send an
answer that reaches the caller several steps later.

```sh
cmake -S tests -B build/sign
cmake --build build/sign --target abd_history abd_explore
ctest --test-dir build/sign -V -R '^abd_(history|explore)$'
```

In `sign`, the first event puts Steve on any one of three disks and
stops the writer. Bob starts a read. Carol starts hers when Bob finishes.
In `race`, two writers start together. Each asks a majority and adds
one to the highest counter it sees. Its own number breaks ties. Carol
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
let Bob read Steve and four more let Carol read Gale. That's a shortest
counterexample in this graph. `duplicate-ack` lets each reader count one
reply twice. `reuse-tag` lets both writers give different names the same
number. Each test checks for its own failure.

The [caller's checker][checker] sees calls and replies. It tries each
legal next call on one variable, remembering the set of calls it has
placed and the current name. It can include a write that lost its reply.
A rejected write has no effect. The result gives an order or the first
prefix with no explanation. The race also checks that Carol read the
higher tag. That extra check needs the protocol's view of the disks.

Tomorrow the Registry has just one inspection berth on the ferry.
Can Alice and Bob [choose a winner](../paxos/index.md) that nobody else
can replace?

[model]: https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/abd/explore.cpp
[search]: https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/support/explore.hpp
[checker]: https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/abd/history.hpp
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
