---
sidebar_label: Run the detector
description: Drive two SWIM detectors in Lean. Let a reply reach A one probe late and follow the printer's incarnation through both timers.
---

# What can a late ACK change?

The SWIM detector combines [probes](./index.md), [suspicion timers](./reports.md)
and [gossip](./gossip.md). Use it to check on a peer when messages can
arrive late. Match an ACK to one probe. Check the news on that ACK
against the latest report about each peer.

## Miss the printer three times

The front desk A pings the upstairs printer C every 10 ms. Drop the
first and third pings. C answers the second one at 11 ms. Delay the reply
until 24 ms. Will A mark C dead at 30 ms?

Run [the example][example] from the [checkout root](../how-to/build-and-test.md):

```sh
lake build QuorumKit.SWIM
lake env lean --run lean/examples/swim/Detector.lean
```

```text
10 ms: A suspects C at incarnation 0
24 ms: The late ACK brings news of incarnation 1
30 ms: A misses probe 3 and still sees C alive
30 ms: If the ACK gets lost, A marks C dead
```

Follow the two numbers A checks at 24 ms:

- The ACK names probe 2. A is waiting for probe 3. Its timer stays set.
- C got the suspicion on the second ping. It raised its incarnation to 1
  and put the news on the reply. A updates C's row and cancels the alarm
  for incarnation 0.

A started probe 3 at 20 ms with incarnation 0 in C's row. The miss
at 30 ms says nothing about incarnation 1. The host delivers the old
alarm at the same time. A ignores it.

Drop the reply and the alarm still matches at 30 ms. A marks C dead.
The printer can be working in both runs.

## Drive one observer

Start with [`Detector.start`][rules]. Give it a fresh node ID and boot
number, the local time and one checked report per other node. The list
of IDs stays fixed. The detector queues its own join for gossip. Each
remote suspicion starts an alarm on this observer's clock.

The host sets the direct wait and the probe period. Allow at least
three waits per period. The example uses 3 ms and 10 ms. A has no
helpers here, so it waits out the period on its own.

Give a suspected peer 20 ms to refute a report. Allow two tries per
report and two reports per packet. The host picks these limits. Peers
must agree on how much fits in a packet.

Pass the time and one event to `Detector.step`:

| Event | What the host passes in |
| --- | --- |
| `probe` | A subject and distinct helpers from the live and suspected peers. An empty helper list is fine. |
| `receive` | The authenticated sender and a packet addressed to this observer. Name only known nodes. Include at most one report per subject. |
| `timeout` | A saved probe timer, including its phase. |
| `expire` | A saved suspicion alarm, including the incarnation and due time. |
| `notice` | A checked report about a remote node, such as its orderly leave. |

Use a monotone clock at each node. A step can refuse an event, for
example a time before the last step or a second probe while one is
running. Keep the old detector on refusal. On success:

1. Keep `next`. Replace the host timers with `next.peer.timer` and
   `next.alarms`. Deliver due timers even if the peer stays silent.
2. Send each packet in `send`. A dropped packet costs a try.
3. Read `result` for a finished probe and `changed` for new remote
   reports with their local observation times. Either can arrive alone.

The host checks identities and routes. These rules assume honest peers.
On an orderly shutdown, pass `next.owner.leave.report` to the host for
publication and stop the detector. Follow the [restart and leave rules](./reports.md#what-if-c-leaves)
to keep delayed packets away from a replacement printer.

## What if A restarts with an alarm in the queue?

A starts probe 1 of C at tick 10. Hold the direct ACK and B's forwarded
answer. Stop A. Give the replacement a fresh node ID and boot number,
then start again from trusted discovery. Discard the old timer queue.
Never restore it from the fee book.

In the [restart case][tests], the new observer also starts probe 1 at
10. Both the probe deadline and the suspicion alarm fall at 20. Try
both old packets and all three old timers. Neither packet names the new
destination. A probe timer names its original boot. A suspicion alarm
names its original observer. Matching the subject, sequence and clock
reading cannot make an old token current.

Now give the new observer C's higher incarnation through discovery at
20. Its own timer still reports a miss for the earlier incarnation.
The fresh report survives. `Session.old_alarm` in the [history proof][history]
checks every row of the new observer across later events.

## Which facts survive a whole run?

[The proofs][history] follow one observer through accepted events.
`Session.sample` finds the row at probe start. `missed_earlier` checks
that a timeout leaves a newer incarnation alone. `Session.rows` follows
each row through the merge rules. `Session.spread` counts outgoing
reports before the network can lose them. [`Session.probes`][probes]
connects the same run to the probe timer and reply checks.

[The tests][tests] try two helpers, a pause and an old ACK carrying a
refutation. The detector gives a local observation. Peers can disagree.
A report never changes a voting group.

Now [pause A for 35 ms](./delays.md). How many working peers will
the four desks mark dead?

[example]: https://github.com/bringhurst/quorumkit/blob/master/lean/examples/swim/Detector.lean
[rules]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SWIM/Detector.lean
[history]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SWIM/History/Detector.lean
[probes]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SWIM/History.lean
[tests]: https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/SWIMDetector.lean
