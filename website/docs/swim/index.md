---
slug: /swim
sidebar_label: SWIM
description: Run a SWIM probe in Lean. Lose a ping, ask a helper to try the printer and see what happens when the observer wakes up late.
---

# SWIM

The upstairs printer has gone quiet halfway through the National Goose
Registry's annual report. From the front desk Alice can see seventeen
geese through the office window. She cannot see the printer.

SWIM checks on a peer by sending it a short message, a **ping**. If the
front desk A gets no reply from printer C, it asks the back desk B to
try. Each check is a **probe**. A counts a reply only for the probe
that sent the ping. The desks also pass news about their neighbors on
these packets. SWIM calls that **gossip**.

QuorumKit runs [the probe][rules] in Lean. The result tells you what A
heard. A missed probe gives A no right to remove C from a voting group.
[Pause A in C](./c.md), [delay C's reply in C++](./cpp.md),
[turn off gossip in Java](../java/probe.md),
[compare two alarms in Python](./python.md) or
[race the deadline in Rust](./rust.md).

## Can B reach the printer?

The printer is working. A sends C a ping at 0 ms. Drop it.
A waits 3 ms and asks B for help. Each message takes 1 ms. Can A hear
back before its 10 ms deadline? Try losing the last message too.

Run [the example][example] from the [checkout root](../how-to/build-and-test.md):

```sh
lake build QuorumKit.SWIM
lake env lean --run lean/examples/swim/Probe.lean
```

```text
7 ms: A heard from C through B
10 ms: A missed C after losing B's reply
90 ms: A ran the timer 80 ms past the deadline
```

| Time | What happens? |
| --- | --- |
| 3 ms | A's direct timer fires. A sends B a request and sets a timer for 10 ms. |
| 4 ms | B gets the request and pings C. |
| 5 ms | C replies to B. |
| 6 ms | B sends C's answer to A. |
| 7 ms | If that message arrives, A records the answer and cancels the timer. |
| 10 ms | If A still has no answer, it records a miss. |

In the last run the front desk stops processing events before its
first timer fires. It wakes up at 90 ms with that timer
still in its queue. It records one miss with a deadline of 10 ms and
an observation time of 90 ms. A sent no requests to helpers. Check A's
80 ms delay before sending someone upstairs. [Try Lifeguard](./pace.md)
to give A longer on its next probe. [Count who missed C](./confirm.md)
to decide how long to wait for C's refutation.
[Warn C on the next ping](./buddy.md) to give it a chance to reply sooner.

## Can yesterday's timer fire today?

1. `Peer.probe` takes the local time, a subject, distinct helpers, a
   round trip estimate and the period. Allow at least three round trips
   per period. The host chooses the sample and when to start each period.
2. `Peer.receive` takes a message and its authenticated sender. C can
   answer directly during either phase. At the deadline the reply is
   too late, even if the host processes it first.
3. Pass the whole timer from `step.next.timer` to `Peer.timeout`. When A
   asks for help, the phase changes. A second copy of the direct timer
   can no longer fire. A new probe gets a new sequence number. A restart
   needs a fresh boot number from the host.

[The proof][history] starts with an idle observer. `Run.old_timer` and
`Run.old_reply` cover any later sequence of calls, including two probes
that start in the same clock tick. `answered` checks the sender, route
and time window. `missed` checks the deadline. [Try the tests][tests]
with two helpers and an unrelated ping during A's probe.

The rules follow [SWIM §3.1, Figure 1][paper]. They assume honest peers
and a monotone clock at each observer. Clocks can differ. To finish a
silent probe, the host must eventually run each timer. The example
measures time to a local result.

What if C is still printing at 10 ms? [Send C the suspicion](./reports.md)
and give it a chance to answer. [Fill C's probe queue](../java/missed-probes.md#fill-the-probe-queue)
and check when Alice gets her Raft receipt. If A and B both miss C for
a minute, [which voter can Alice move](../java/power-cut.md)?
What if [a new printer takes C's address](../java/printer-directory.md)?

[example]: https://github.com/bringhurst/quorumkit/blob/master/lean/examples/swim/Probe.lean
[rules]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SWIM/Probe.lean
[history]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SWIM/History.lean
[tests]: https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/SWIM.lean
[paper]: https://www.cs.cornell.edu/projects/Quicksilver/public_pdfs/SWIM.pdf
