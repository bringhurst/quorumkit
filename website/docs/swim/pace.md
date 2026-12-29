---
sidebar_label: Lifeguard probes
description: Try Lifeguard's probe timers in Lean. Drop a helper's reply and measure false alarms when the observer pauses.
---

# How long should A wait after a miss?

The printer at C goes quiet. A asks B to ping it. B hears nothing
and calls back to say it tried. What if A misses that call too?
A might be slow reading its own messages.

[Lifeguard §IV-A][paper] gives each observer a score. A higher score
gives the observer more time on its next probe. In this Lean experiment
A normally checks a peer every 10 ms. Expect 20 ms after a miss and
30 ms if A misses B's call too.

## Lose B's call

Run [the example][example] from the [checkout root](../how-to/build-and-test.md):

```sh
lake build QuorumKit.SWIM.Lifeguard.Probe
lake env lean --run lean/examples/swim/Pace.lean
```

```text
A heard B. Score 1, ask at 16 ms, deadline 30 ms
A missed B. Score 2, ask at 19 ms, deadline 40 ms
```

At 0 ms A pings C. At 3 ms A asks B for help. B pings C at 4 ms.
Drop both pings. At 7 ms B sends a negative acknowledgment (NACK).
B waits 80% of its 3 ms base timeout, rounded up to a whole tick.
In the first run A gets the NACK at 8 ms. In the second we drop it.

A's first probe ends at 10 ms in both runs. A starts the next one
right away. [The probe rule][pace] multiplies the 3 ms direct wait
and the 10 ms period by the score plus one. Keep those times for the
whole period, even if C answers early.

Start at zero. Keep the score between zero and eight.

- Add one for a miss. If A is still waiting for a NACK from one or
  more helpers, add one more point.
- Subtract one for a successful probe.
- Add one each time A raises its incarnation to refute a report.
  If the same ACK ends a probe, score the probe first.

What if C answers B at 8 ms? B still forwards the ACK. A gets it at
9 ms and counts a success. [Try 10 ms][tests] to see the deadline win.

## Pause the observer

[Record and replay four detectors](./delays.md#replay-four-detectors). Find the
`+pace` runs after the basic SWIM runs. Match each run by the fault
and the four starting positions. Rotate the sample order every 10 ms
in both runs. Skip a turn if the desk is asleep or the previous period
is still running. The 20 ms suspicion timer stays fixed. Try
[checking who missed C](./confirm.md) in a separate run to vary that timer.

Read each pair as `value:runs`. For each change, subtract the basic
run's result. `open` means some rows still disagree with their owners
at 120 ms.

```text
crash+pace
  first miss (ms)  10:19 20:7 30:1
  first to last suspicion (ms)  0:3 1:6 2:5 4:2 10:9 20:2
  local expirations  2:2 3:25
  all see C dead (ms)  30:1 31:4 32:7 34:1 40:7 41:2 44:1 50:4
  probes  33:27
  NACKs sent  3:27
  suspicions sent  6:6 7:14 8:3 9:4
  first miss to first death (ms)  20:27
  extra time until all see C dead (ms)  0:16 2:2 8:9
well+pace
  relayed replies  0:81
  misses  0:81
  false suspicions  0:81
  false deaths  0:81
cut+pace
  relayed replies  8:81
  misses  0:81
  false suspicions  0:81
  false deaths  0:81
pause+pace
  relayed replies  0:81
  misses  4:81
  false suspicions  5:15 6:66
  false deaths  0:4 1:9 2:18 3:33 4:15 5:2
  probes  38:72 39:5 40:4
  NACKs sent  3:81
  suspicions sent  10:5 11:14 12:3 13:6 14:14 15:10 16:20 17:3 18:6
  local expirations  0:4 1:9 2:18 3:33 4:15 5:2
  A's target refutes after wake (ms)  1:66 2:15
  current after wake (ms)  5:10 6:21 15:5 16:17 25:2 26:7 35:4 36:2 45:1 open:12
  change in false deaths  -1:19 0:51 1:6 2:5
```

The first miss came at the same time in all 27 crash pairs. Every
paced run skipped three probes and sent three NACKs. Skipping those
probes cost the desks six chances to send gossip on pings and replies.
In 11 pairs the last desk marked C dead 2 or 8 ms later.

In the 81 pauses A sleeps from 1 to 36 ms. Every run has four misses.
The score first changes after a miss. By then someone already suspects
a healthy peer. Count the changes to `dead` across all four desks.
Pacing cut the count in 19 pairs, left it unchanged in 51 and raised
it in 11.

### How did four desks report five deaths?

Find `swim2 pause+pace 2 1 1 1` and `swim2 pause 2 1 1 1` in the trace.
At 30 ms B, C and D all miss A. A wakes at 36 ms and misses D. D hears
about it and raises its incarnation at 37 ms.

In the basic run C passes D's answer to A at 52 ms. In the paced run
A starts a 20 ms period at 40 ms and skips the probe of C at 50 ms.
B, C and D mark A dead at 50 ms. A and C mark D dead at 56 and 57 ms.
D's news reaches C at 61 ms and A at 62 ms.

These counts cover the listed schedules. Skipping turns can skip a
peer several times. The experiment makes no promise of fair sampling.

Assume honest peers and authenticated senders. Each host uses one
monotone clock for all events at its desk. NACKs travel as separate
events on the same links. They carry the probe ID and no gossip.
The native SDK uses basic [SWIM1](./wire.md). A suspicion gives the
observer no votes.

[The proofs][proof] check the new timers in `started`. `heard` checks
which helper can clear its name. `ordinary` shows that SWIM still handles
every reply, timeout and report. [The checker][check] queues its own events
and compares each timer, NACK and SWIM packet with the Lean run.

[paper]: https://arxiv.org/abs/1707.00788
[example]: https://github.com/bringhurst/quorumkit/blob/master/lean/examples/swim/Pace.lean
[pace]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SWIM/Lifeguard/Probe.lean
[tests]: https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/LifeguardProbe.lean
[proof]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SWIM/History/Lifeguard/Probe.lean
[check]: https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/swim/reference.py
