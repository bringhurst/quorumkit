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
lake env lean examples/abd/Sign.lean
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
   same number in the order they arrived.
4. [Check the account][proof]. A later read can see the same number.
   A later write must take a higher one. The order respects real time
   and explains the name on every completed read.

## What does the theorem assume?

`QuorumKit.ABD.History.Trace.linearizable` covers finite client histories
of one fixed register with one writer. Calls by one client run in order.
After a crash a client with an outstanding request starts a fresh session.
Each reservation survives a restart. A server keeps its last complete
image. Each report and acknowledgment describes a real observation during
the call. The proof allows old copies to arrive late.

The proof uses no clock. To finish, a reader needs replies from enough
servers on **both** trips. A writer that owns the counter needs one trip.
With a majority reachable, working disks and eventual delivery of retries
and replies, even a server that has moved on to Shirley can help Bo finish.
A partition can leave him waiting.

Now [try a drawing](../paxos/index.md). What changes when Bo and Ada each
want to pick a winner that nobody else can replace?

[abd]: https://groups.csail.mit.edu/tds/papers/Attiya/JACM95.pdf
[example]: https://github.com/bringhurst/quorumkit/blob/master/examples/abd/Sign.lean
[server]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ABD/Server.lean
[spec]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Specification/AtomicRegister.lean
[broken]: https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/ABD.lean
[working]: https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/Sign.lean
[disk]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ABD/History/Disk.lean
[read]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ABD/History/Read.lean
[order]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ABD/History/Order.lean
[proof]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ABD/History/Linearizability.lean
