---
sidebar_label: Lifeguard Buddy System
description: Warn a suspected peer on the next ping. Measure how soon the peer can refute the suspicion and whose news has to wait.
---

# Will C hear that B suspects it?

B suspects the printer at C. It sends its last copy of the suspicion
to D. Now A asks B to ping C. What should B put in the one free slot?

Put the suspicion about C first. That gives C a chance to
[refute it](./reports.md) as soon as the ping arrives.
[Lifeguard §IV-C][paper] calls this the Buddy System.

## Ask B for help

Run [the example][example] from the [checkout root](../how-to/build-and-test.md):

```sh
lake build QuorumKit.SWIM.Lifeguard.Buddy
lake env lean --run lean/examples/swim/Buddy.lean
```

```text
2 ms: B sends its last copy to D
4 ms: B warns C on the ping it sends for A
5 ms: C replies at incarnation 1
6 ms: B cancels its alarm
```

B gets one ordinary send per report. Check the same request with
[basic SWIM](./gossip.md). B's queue has run out of news. Its ping
carries no reports. C can answer that ping without ever hearing about
the suspicion. B still needs a higher incarnation to cancel the alarm.

[The Buddy System][rule] checks B's row for C after reading A's
request. If B suspects C, it puts that report first on every ping to
C, including pings B starts on its own. Charge each send, even a lost
one. Skip C when filling the rest of the slots in ordinary gossip
order. With zero slots the ping carries no warning.

C raises its incarnation once when the warning matches. In this run
C's news fits on the ACK. A busy desk may have to send the refutation
later. Requests to helpers and replies follow ordinary gossip order.

## Give each packet one slot

[Record and replay four detectors](./delays.md#replay-four-detectors). The four
desks run in one Lean process. A sleeps from 1 ms to 36 ms. On waking
it runs the overdue timer for its first probe. Measure the time from
then until the peer A missed raises its incarnation.

With two slots, that takes 1 or 2 ms in all 81 `pause` runs. Adding
`+buddy` sends 46 more copies of suspicions. Every pair has the same
refutation time and the same number of false deaths.

Now repeat the pause with one slot. Compare `swim2 crowded 2 0 0 1`
and `swim2 crowded+buddy 2 0 0 1`. Both use the same links, timers and
starting positions. A, B, C and D are desks 0 through 3.

| Time | What happens with one slot? |
| --- | --- |
| 36 ms | A wakes, suspects D and tells B and C. |
| 50 ms | B and C warn D on pings 47 and 48. |
| 51 ms | D receives the warnings and answers both pings at incarnation 1. |
| 52 ms | B and C learn about 1 and cancel their alarms. |
| 56 ms | A still marks D dead. |
| 61 ms | A hears about 1 from B. |

In the basic run pings 47 and 48 carry the news that A is alive.
B and C mark D dead at 57 ms. D hears the news on B's ACK at 62 ms.

Across the 81 pairs D gets an 11 ms head start in three runs. The
number of false deaths falls from 255 to 251. The desks send 1,244
copies of suspicions, up from 1,202.

### Whose news had to wait?

Try offsets `2 1 0 0`. D has already refuted the suspicion at 38 ms.
B has yet to hear about it. At 40 ms B warns D again in packet 39.
That uses the only slot that would have brought D the news that A is
alive. D still lists A as dead at 120 ms.

With one slot, each policy ends with 13 runs still open. Two runs
catch up only with the Buddy System. Two catch up only with basic SWIM.

## Compare the runs

Leave [pacing](./pace.md) and [corroboration](./confirm.md) off.
Give each report three ordinary sends. Count every copy of a suspicion
on a packet, including drops. When all four peers are running, count
every local change to `dead`. Each pair below reads `value:runs`. `open` means at
least one remote row still disagrees with its owner at 120 ms.

```text
crash+buddy
  first miss (ms)  10:19 20:7 30:1
  first to last suspicion (ms)  0:3 1:6 2:5 4:2 10:9 11:2
  local expirations  2:13 3:14
  all see C dead (ms)  30:1 31:4 32:14 40:1 41:2 42:4 50:1
  probes  36:27
  NACKs sent  0:27
  suspicions sent  8:2 9:15 10:8 11:2
  first miss to first death (ms)  20:27
  extra time until all see C dead (ms)  0:27
well+buddy
  relayed replies  0:81
  misses  0:81
  false suspicions  0:81
  false deaths  0:81
cut+buddy
  relayed replies  8:81
  misses  0:81
  false suspicions  0:81
  false deaths  0:81
pause+buddy
  relayed replies  0:81
  misses  4:81
  false suspicions  5:15 6:66
  false deaths  0:5 1:13 3:48 4:15
  probes  45:81
  NACKs sent  0:81
  suspicions sent  11:2 12:2 13:14 14:8 15:4 16:14 17:12 18:13 19:6 20:6
  local expirations  0:5 1:13 2:18 3:33 4:12
  A's target refutes after wake (ms)  1:66 2:15
  current after wake (ms)  5:19 6:16 15:21 16:5 25:3 26:3 35:1 open:13
  change in false deaths  0:81
crowded
  relayed replies  0:81
  misses  4:81
  false suspicions  5:24 6:57
  false deaths  0:2 1:9 2:4 3:36 4:23 5:4 6:3
  probes  45:81
  NACKs sent  0:81
  suspicions sent  11:2 12:7 13:10 14:14 15:19 16:15 17:7 18:7
  local expirations  0:2 1:9 2:19 3:27 4:18 5:4 6:2
  A's target refutes after wake (ms)  1:58 2:17 5:3 26:3
  current after wake (ms)  5:1 6:5 15:19 16:14 25:14 26:6 35:4 45:3 46:1 56:1 open:13
crowded+buddy
  relayed replies  0:81
  misses  4:81
  false suspicions  5:24 6:57
  false deaths  0:2 1:9 2:4 3:36 4:24 5:6
  probes  45:81
  NACKs sent  0:81
  suspicions sent  11:2 12:5 13:6 14:15 15:19 16:8 17:15 18:6 19:2 20:3
  local expirations  0:2 1:9 2:19 3:27 4:20 5:4
  A's target refutes after wake (ms)  1:58 2:17 5:3 15:3
  current after wake (ms)  5:1 6:5 15:15 16:16 25:16 26:7 35:5 45:2 46:1 open:13
  change in false deaths  -2:1 -1:2 0:78
```

When C crashes, the last observer marks it dead at the same time in
both runs of each pair. The desks send 12 more copies of suspicions
across the 27 crashes.

These counts cover the listed schedules. All peers start with live
rows. Assume honest peers, authenticated links and a monotone clock at each desk.
A warning needs a ping with room for it and a working path to its
subject. Every observer still needs a path back for the refutation.

[The Lean proofs][proof] follow the warning through `first` and
`delivered`. `unchanged` compares the two detectors on one event.
They send the same probe messages. Their gossip can change what a
desk hears next. [The tests][tests] deliver the same helper ping twice
through [SWIM1](./wire.md). [The Python checker][check] predicts the
reports on each packet. The native SDK runs basic SWIM. A timeout
gives the observer no right to remove a voter.

[paper]: https://arxiv.org/abs/1707.00788
[example]: https://github.com/bringhurst/quorumkit/blob/master/lean/examples/swim/Buddy.lean
[rule]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SWIM/Lifeguard/Buddy.lean
[proof]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SWIM/History/Lifeguard/Buddy.lean
[tests]: https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/LifeguardBuddy.lean
[check]: https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/swim/reference.py
