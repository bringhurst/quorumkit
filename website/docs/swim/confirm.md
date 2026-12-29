---
sidebar_label: Lifeguard suspicions
description: Count the desks that missed the same printer. Replay Lifeguard's suspicion timers and measure false alarms and crash detection time.
---

# Did B miss C too?

A misses the printer at C and tells B. A moment later B sends back
that same news. How many desks tried the printer? Just A. Now let B
try C and miss. How much longer should A wait?

[Lifeguard §IV-B][paper] gives C more time to answer a lone suspicion.
Each new observer that misses C can shorten the wait. The clock starts
when A first suspects C.

## Send A its own report

Run [the example][example] from the [checkout root](../how-to/build-and-test.md):

```sh
lake build QuorumKit.SWIM.Lifeguard.Suspicion
lake env lean --run lean/examples/swim/Confirm.lean
```

```text
A misses C at 10 ms. Alarm at 50 ms
B repeats A's report. Alarm at 50 ms
B misses C too. Alarm at 38 ms
D's report arrives at 32 ms. The alarm was due at 30 ms. Fire now
```

At 12 ms B sends A a ping carrying A's own suspicion. At 14 ms B
sends another ping with news of its own miss. A moves its alarm up
by 12 ms. By the time D's news arrives, A has waited 22 ms. A marks
C dead before it packs the reply to D. Replace the timer list after
every step. A confirmation can move an alarm without changing a report.

[The Lean rule][rule] counts distinct observers for the same subject
and incarnation. With four desks, two other desks can confirm
A's miss. Set `K = 2`, a minimum of 20 ms and a maximum of 40 ms.
For `n` origins, round `40 - 20 × log(n) / log(3)` up to a whole tick.
The three waits are 40, 28 and 20 ms. If A first hears B's suspicion,
A's own later miss counts as a second origin.

Give each origin three sends per desk. At most one report about C
fits on a packet. Pick the origin with the fewest sends and break ties
in arrival order. A lost packet spends a try. Keep each name after
its last send so a duplicate gets no more tries. [C's refutation](./reports.md)
starts a new incarnation and clears the old names and alarm.

## Pause A

[Record and replay four detectors](./delays.md#replay-four-detectors). Find the
`+confirm` schedules. The probes use the original 3 ms direct wait and
10 ms period. Leave [probe pacing](./pace.md) off to measure the effect
of the suspicion rule alone.

Look for `swim2 pause+confirm 2 1 1 1`. The desks are numbered 0 to 3.
In `watch 0 0 70`, the first zero names A, the next gives its incarnation
and 70 is the deadline in milliseconds. On each send, `from:` names
the observer behind each suspicion in packet order.

| Time | What C hears about A |
| --- | --- |
| 30 ms | C misses A and sets an alarm for 70 ms. |
| 31 ms | B's ping carries B's own suspicion. C moves the alarm to 58 ms. |
| 38 ms | C hears B's suspicion again and keeps the 58 ms alarm. |
| 50 ms | B and D mark A dead. C still has 8 ms left. |
| 51 ms | C learns that A has advanced to incarnation 1. C cancels the alarm. |

Compare each run with basic SWIM at the same four offsets on the same
links. Each pair reads `value:runs`. Count every change to `dead` at
any desk. Count a suspicion each time a packet carries it, including
packets the network drops. `open` means at least one remote row still
disagrees with its owner at 120 ms.

```text
crash+confirm
  first miss (ms)  10:19 20:7 30:1
  first to last suspicion (ms)  0:3 1:6 2:5 4:2 10:9 11:2
  local expirations  1:2 2:14 3:11
  all see C dead (ms)  30:1 32:3 34:4 38:6 40:1 41:4 42:2 44:1 48:3 50:1 58:1
  probes  36:27
  NACKs sent  0:27
  suspicions sent  11:1 12:4 13:4 14:3 15:7 16:8
  first miss to first death (ms)  20:11 21:16
  extra time until all see C dead (ms)  0:8 2:5 6:2 7:6 9:4 16:2
relay+confirm
  first miss (ms)  10:4 20:4 30:4
  first to last suspicion (ms)  2:12
  local expirations  2:12
  all see C dead (ms)  51:4 61:4 71:4
  suspicions sent  9:12
  first miss to first death (ms)  40:12
well+confirm
  relayed replies  0:81
  misses  0:81
  false suspicions  0:81
  false deaths  0:81
cut+confirm
  relayed replies  8:81
  misses  0:81
  false suspicions  0:81
  false deaths  0:81
pause+confirm
  relayed replies  0:81
  misses  4:81
  false suspicions  5:15 6:66
  false deaths  0:11 1:7 2:15 3:38 4:10
  probes  45:81
  NACKs sent  0:81
  suspicions sent  15:2 16:4 17:5 18:5 19:9 20:11 21:12 22:7 23:5 24:13 25:8
  local expirations  0:11 1:20 2:32 3:12 4:6
  A's target refutes after wake (ms)  1:66 2:15
  current after wake (ms)  5:20 6:16 15:20 16:5 25:6 35:1 open:13
  change in false deaths  -2:2 -1:22 0:57
```

Across 81 pauses the number of false deaths fell from 217 to 191.
There were fewer in 24 runs and the same number in 57. The desks sent
1,693 copies of suspicions, up from 1,250. In 13 runs some rows still
needed a refutation at the end.

When C crashed, the first miss came at the same time in each pair.
The last desk marked C dead at the same time in eight runs and 2 to
16 ms later in 19 runs. Try `crash+confirm 0 0 0 0`. A and B miss C
at 20 ms. By 31 ms A knows of three misses and B knows of two. A's
alarm fires at 40 ms. B waits until 48 ms.

In `relay+confirm` only A probes C. All three surviving desks hear
the news within 2 ms. They send nine copies of the same suspicion.
A waits the full 40 ms in all 12 runs.

These measurements cover the listed schedules. Each desk uses a local
monotone clock. The Lean host gets each sender's identity from the simulated
link and trusts honest relays to name the original observer. It carries
those names alongside the [SWIM1 bytes](./wire.md). The native SDK runs
basic SWIM. No number of suspicions can remove a voter.

[The proofs][proof] check which reports can shorten the wait, when an
alarm fires and how each step keeps the origins distinct. `spent` counts
each origin's sends across a batch of packets. [The tests][tests] deliver
two confirmations on one ping. [The Python checker][check] computes
the logarithm and checks every packet and timer in the trace.

[paper]: https://arxiv.org/abs/1707.00788
[example]: https://github.com/bringhurst/quorumkit/blob/master/lean/examples/swim/Confirm.lean
[rule]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SWIM/Lifeguard/Suspicion.lean
[proof]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SWIM/History/Lifeguard/Suspicion.lean
[tests]: https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/LifeguardSuspicion.lean
[check]: https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/swim/reference.py
