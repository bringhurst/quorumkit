---
sidebar_label: ABD
slug: /abd
description: Use ABD to read and replace one value across replicas. See how a read can finish an interrupted write.
---

# ABD

ABD makes several copies of a value behave like one shared variable,
called an *atomic register*. Use it for a value that each write
replaces in full, such as a service address or the name on a sign.

A writer sends out a new version. A reader asks a majority of replicas
for their copies and writes back the newest version it finds. Both
operations wait for a majority to confirm that version or a newer one.
That keeps later reads from going backwards.

## Why does Bo have to write anything?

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

In the [original algorithm][abd] by Attiya, Bar-Noy and Dolev, one
writer gives each new name a higher number. Bo sees version 1 at A
and version 0 at B. On his second trip, the **write-back**, he sends
`1, Steve` to all three doors. A and B confirm version 1. Now Bo can
leave.

B has Steve. C can still have Moon. Every pair of doors includes at
least one of A and B. Follow the [server rule][server] if Ada has
already written *Shirley* at number 2 when B gets Bo's message. What
number should B keep? Can it still answer Bo?

## Run a register

Try the same interrupted write through the [language APIs](../api/index.md).
Each door has its own copy. Pull the plug after the first save.

- <span id="keep-the-names-in-c" />[C: Pick the reply to copy](./c.md).
  <span id="can-a-one-door-shop-reply-right-away" />[Cut power during a save](./c.md#can-a-one-door-shop-reply-right-away)
  or <span id="can-bo-finish-an-interrupted-write-in-c" />[stop two doors](./c.md#can-bo-finish-an-interrupted-write-in-c).
- <span id="lose-every-packet-from-ada" />[C++: Drop every packet from Ada](./cpp.md).
  <span id="take-a-door-offline-in-c" />[Replay the read](./cpp.md#take-a-door-offline-in-c),
  then <span id="give-every-door-a-paintbrush" />[race two writers](./cpp.md#give-every-door-a-paintbrush).
- [Java: Read the sign twice](../java/sign.md). Add [a second writer](../java/writers.md)
  and [serve both doors](../java/doors.md).
- <span id="what-if-b-changes-the-name-before-replying" />[Python: Wait again after a timeout](./python.md).
- <span id="read-b-and-c-in-rust" />[Rust: Reopen the writer](./rust.md).

## Can Rust reopen a sign last used by C?

A acknowledges B's second write. B shuts down before the reply arrives.
Reopen B in Rust and start a third write. Can the old reply finish it?

Build and move the [Java SDK](../how-to/package.md#will-the-java-bridge-find-the-driver).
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
[the two cuts in C](./c.md#can-a-one-door-shop-reply-right-away).

## Follow the proof

- <span id="put-the-day-back-in-order" />[Place Bo's read in a history](./history.md).
  <span id="what-if-bo-can-write-too" />[Give Bo a paintbrush too](./history.md#what-if-bo-can-write-too).
- <span id="can-a-late-reply-finish-a-new-read" />[Deliver an old acknowledgment](./history.md#can-a-late-reply-finish-a-new-read)
  or <span id="can-bo-save-a-trip" />[try a one-trip read](./history.md#can-bo-save-a-trip).
- <span id="what-does-the-theorem-assume" />[Check the assumptions](./history.md#what-does-the-theorem-assume).
  <span id="find-the-shortest-bad-morning" />[Find the shortest failure](./history.md#find-the-shortest-bad-morning) when Bo skips write-back.

[abd]: https://groups.csail.mit.edu/tds/papers/Attiya/JACM95.pdf
[example]: https://github.com/bringhurst/quorumkit/blob/master/lean/examples/abd/Sign.lean
[server]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ABD/Server.lean
