---
sidebar_label: ABD
slug: /abd
description: Use ABD to read and replace one value across replicas. See how a read can finish an interrupted write.
---

# ABD

The National Goose Registry posts the name of the next goose due for
inspection at each of its three doors. Bob has come to read the notice.

Dave hands him a paintbrush.

<span id="why-does-bo-have-to-write-anything" />

## Why does Bob have to write anything?

Yesterday all three boards said *Gale*. This morning Alice got as far
as changing the one at the front desk to *Steve* before the power failed.
Each board has a number beside the name. A higher number means a later edit.

| A: Front desk | B: South door | C: Side entrance |
| --- | --- | --- |
| 1, Steve | 0, Gale | 0, Gale |

Bob can see the front desk from the south door. Which goose will he
call in? Carol arrives at the side entrance after the front desk has
closed. She checks her own notice and the one at the south door.

If Bob handed the paintbrush straight back, whom will Carol call in?

## Try both trips

Run this from the repository root with [Lean installed](../how-to/build-and-test.md).

```sh
lake build QuorumKit.ABD QuorumKit.ABD.History HistoryTests.Sign
lake env lean lean/examples/abd/Sign.lean
```

```text
some ("Steve", "Gale", "Steve")
```

The [example][example] gives Bob the first answer. He finds Steve at A.
If he goes straight home, Carol finds Gale at both B and C. That's the
middle answer. The last one is hers too, this time with the paintbrush.

In the [original algorithm][abd] by Attiya, Bar-Noy and Dolev, one
writer numbers the edits. A reader asks a majority of servers and picks
the newest pair. On a second trip, the **write-back**, Bob sends that
same pair to all three. Follow just the replies he needs. Where does
Carol pick up the name?

```mermaid
sequenceDiagram
    accTitle: How Steve gets from A to C
    accDescr: B saves Steve and confirms with A. Carol can then read Steve at C by asking B.
    participant A as Front desk
    participant B as South door
    participant C as Side entrance
    Note over A,B: Bob reads at the south door
    B->>A: Which name?
    A-->>B: 1, Steve
    Note over B: Save 1, Steve
    B->>A: Copy 1, Steve
    A-->>B: Already saved
    Note over A,B: Bob leaves with Steve
    C->>B: Carol asks
    B-->>C: 1, Steve
```

A and B have both confirmed version 1. Every pair of doors includes at
least one of them. Carol picks Steve and takes her own second trip.

That's how several copies act like one shared variable, an **atomic
register**. Each write replaces the whole value. Both reads and writes
wait for a majority to confirm that version or a newer one before they
return. The [proof](./history.md) shows why later reads can't go back.

What if B already has *Shirley* at number 2 when Bob asks it to save
Steve? Check the [server rule][server]. Which number does B keep? Can
it still answer Bob?

## Run a register

Try the same interrupted write through the [language APIs](../api/index.md).
Each door has its own copy. Pull the plug after the first save.

- <span id="keep-the-names-in-c" />[C: Pick the reply to copy](./c.md).
  <span id="can-a-one-door-shop-reply-right-away" />[Cut power during a save](./c.md#can-a-one-door-register-reply-right-away)
  or <span id="can-bo-finish-an-interrupted-write-in-c" />[stop two doors](./c.md#can-bob-finish-an-interrupted-write-in-c).
- <span id="lose-every-packet-from-ada" />[C++: Drop every packet from Alice](./cpp.md).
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
Keep `kit` from that example. From the repository root, with Python 3.11
or later, [uv](https://docs.astral.sh/uv/getting-started/installation/)
and Rust 1.85 or later, run:

```sh
./tests/interop/abd/test.sh "$kit/sdk"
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
one host before opening the next.

Then each SDK saves a 65,536-byte value at A. All five SDKs take a turn
reopening A and answering B's query. That's 25 writer and reader pairs.
B already has its own copy. Check the bytes in A's report before B
chooses a value. B can hide a stale report by choosing its own copy.
Writing the same tag back to A leaves its disk generation at 2.

For a power cut during a save, try [the two cuts in C](./c.md#can-a-one-door-register-reply-right-away).

## Follow the proof

- <span id="put-the-day-back-in-order" />[Place Bob's read in a history](./history.md).
  <span id="what-if-bo-can-write-too" />[Give Bob a paintbrush too](./history.md#what-if-bob-can-write-too).
- <span id="can-a-late-reply-finish-a-new-read" />[Deliver an old acknowledgment](./history.md#can-a-late-reply-finish-a-new-read)
  or <span id="can-bo-save-a-trip" />[try a one-trip read](./history.md#can-bob-save-a-trip).
- <span id="what-does-the-theorem-assume" />[Check the assumptions](./history.md#what-does-the-theorem-assume).
  <span id="find-the-shortest-bad-morning" />[Find the shortest failure](./history.md#find-the-shortest-bad-morning) when Bob skips write-back.

[abd]: https://groups.csail.mit.edu/tds/papers/Attiya/JACM95.pdf
[example]: https://github.com/bringhurst/quorumkit/blob/master/lean/examples/abd/Sign.lean
[server]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ABD/Server.lean
