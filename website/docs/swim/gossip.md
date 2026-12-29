---
sidebar_label: Gossip on a probe
description: Send a SWIM suspicion and a refutation on the next probe. See what happens when B has room for just the ACK.
---

# Can A get the ACK and miss the news?

At 17 ms the front desk gets the upstairs printer's acknowledgment
(ACK). At 30 ms it marks the printer dead. The back desk had the news
that would have saved it. How much space was left on the reply?

SWIM uses spare room on a packet to spread reports about other nodes.
It calls this *gossip*. Give each packet a few slots. The reports the
sender has sent the fewest times go first.

## Lose A's first copy

The front desk A [suspects printer C](./reports.md) at 10 ms. A tries
C again and puts the suspicion on the ping. Drop that packet. A can
send one more copy, this time to the back desk B. Give B room for one
report on the return trip. Then try the same run with room for just
the ACK. Which packet stops the alarm?

Run [the example][example] from the [checkout root](../how-to/build-and-test.md):

```sh
lake build QuorumKit.SWIM
lake env lean --run lean/examples/swim/Gossip.lean
```

```text
17 ms: A gets the ACK in both runs
17 ms: One slot. A sees C alive at 1
30 ms: No room. A marks C dead at 0
```

The last number on each line about C is its incarnation. Follow the
second copy of the suspicion through B:

| Time | Packet | Report on the packet |
| --- | --- | --- |
| 13 ms | A asks B to try C. | A suspects C at 0. |
| 14 ms | B pings C. | B passes on the suspicion. |
| 15 ms | C answers B. | C refutes the suspicion with `alive` at 1. |
| 16 ms | B forwards the ACK to A. | B has room for one report in the first run. |

B replaces the suspicion with C's answer. In the first run, B sends
that answer with the ACK. A learns about 1 at 17 ms. When the alarm
for 0 fires, A ignores it.

In the second run, B has room for just the ACK. A finishes the probe.
The alarm still fires at 30 ms. B can put C's answer on a later packet.

## Which report goes next?

Call [`Gossip.record`][rules] with the local node's own announcement
or the report from a remote row after merging. A new report about C
replaces the previous one and starts with zero sends. A duplicate or
older report changes nothing.

Call `Gossip.attach` once per outgoing packet. Pass the number of
reports that fit after the probe message. For example, if B has sent
C's report once and just heard D left, D goes first. Break ties in
arrival order. Use the returned gossip state for the next packet,
even when sending to two helpers in one step. A lost packet costs a try.

The host picks a copy limit when it starts the sender. The example uses
two. [SWIM §4.1][paper] describes how to raise the limit with group size.
QuorumKit uses one list for all four states. The host checks identities
and admits reports only for known nodes. Keep each node's last report
after its final send so an old copy cannot start another round. Include
[departed nodes](./reports.md#what-if-c-leaves) in the space budget.

## What does a send prove?

[The proofs][history] follow one sender from an empty table.
`Spread.space` counts at most one entry per known node. `Spread.distinct`
checks the subjects on one packet. `priority` compares each selected
report with every report that had to wait. `Spread.copies_sent` counts
copies of the same report across all sends, replacements and replays.
[The tests][tests] try a delayed suspicion after a refutation.

Every copy can get lost. Even with a working route, the sender needs
another probe with room and a chance to reach the right peer. A finite
number of tries gives no delivery guarantee. Gossip has no vote.

Now [run the detector](./detector.md) and delay C's ACK until the next
probe. Which timer can it stop?

[example]: https://github.com/bringhurst/quorumkit/blob/master/lean/examples/swim/Gossip.lean
[rules]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SWIM/Gossip.lean
[history]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SWIM/History/Gossip.lean
[tests]: https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/SWIMGossip.lean
[paper]: https://www.cs.cornell.edu/projects/Quicksilver/public_pdfs/SWIM.pdf
