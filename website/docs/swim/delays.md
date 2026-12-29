---
sidebar_label: Measure a pause
description: Measure SWIM detection and gossip delays at four desks. Count false suspicions and deaths when A sleeps through three probe periods.
---

# How many peers can one pause fool?

SWIM checks on peers and spreads the news on the same packets. When
the printer stops, measure two delays. How long before someone misses
C? How much longer before everyone suspects C?

Start four [detectors](./detector.md) on one virtual clock. A and B
are the front and back desks. D handles the mail. Stop printer C at
time zero. Try each starting order with room for gossip and with no room.
Which time would you expect to change?

<span id="replay-the-shop" />

## Replay four detectors

Build the [C++ host][host] from the [checkout root](../how-to/build-and-test.md)
with CMake, a C++20 compiler and Lean. Run one pause. The four numbers
are starting offsets in each desk's list of neighbors, starting at zero.

```sh
cmake -S tests -B .lake/build/smoke-cmake -DQUORUMKIT_BUILD_SWIM=ON
cmake --build .lake/build/smoke-cmake --target swim_schedule
.lake/build/smoke-cmake/swim_schedule pause 2 0 0 0
```

Look for `36 0 timeout 1 3`. The front desk wakes at 36 ms and runs
the timer due at 3 ms before it reads packet 4. Omit the arguments to
run all 1,305 schedules. The host needs no Python runtime.

Use [uv](../how-to/build-and-test.md#check-the-python-code) to compare
every packet with the predictions and check the counts. The replay
command also reads `swim2` recordings made with the earlier Lean clock.

```sh
uv run --locked python tests/simulation/swim/measure.py --record .lake/swim.replay
uv run --locked python tests/simulation/swim/measure.py --replay .lake/swim.replay
```

Read the basic SWIM runs first. The `+pace` runs measure
[Lifeguard's probe timers](./pace.md). The `+confirm` runs try
[shorter waits after a second miss](./confirm.md) on the same clock.
The `+buddy` runs [warn the suspect on each ping](./buddy.md).

Each pair below reads `value:runs`. For example, `10:19` means 19 runs
had their first miss at 10 ms. All times are virtual. `open` means we
reached 120 ms without seeing the change.

```text
crash
  first miss (ms)  10:19 20:7 30:1
  first to last suspicion (ms)  0:3 1:6 2:5 4:2 10:9 11:2
  local expirations  2:13 3:14
  all see C dead (ms)  30:1 31:4 32:14 40:1 41:2 42:4 50:1
  probes  36:27
  NACKs sent  0:27
  suspicions sent  8:2 9:25
  first miss to first death (ms)  20:27
quiet
  first miss (ms)  10:19 20:7 30:1
  first to last suspicion (ms)  0:3 10:12 20:12
  local expirations  3:27
  all see C dead (ms)  30:1 40:7 50:19
relay
  first miss (ms)  10:4 20:4 30:4
  first to last suspicion (ms)  2:12
  local expirations  3:12
  all see C dead (ms)  32:4 42:4 52:4
  suspicions sent  9:12
  first miss to first death (ms)  20:12
silent
  first miss (ms)  10:4 20:4 30:4
  first to last suspicion (ms)  open:12
  local expirations  1:12
  all see C dead (ms)  open:12
well
  relayed replies  0:81
  misses  0:81
  false suspicions  0:81
  false deaths  0:81
cut
  relayed replies  8:81
  misses  0:81
  false suspicions  0:81
  false deaths  0:81
pause
  relayed replies  0:81
  misses  4:81
  false suspicions  5:15 6:66
  false deaths  0:5 1:13 3:48 4:15
  probes  45:81
  NACKs sent  0:81
  suspicions sent  11:2 12:4 13:21 15:3 16:22 17:12 18:17
  local expirations  0:5 1:13 2:18 3:33 4:12
  A's target refutes after wake (ms)  1:66 2:15
  current after wake (ms)  5:19 6:16 15:21 16:5 25:3 26:3 35:1 open:13
```

Count each probe when a desk starts it. Count each copy of a suspicion
when it goes on a packet, including a packet the network drops.
Only the [paced runs](./pace.md) use negative acknowledgments (NACKs).

Each desk starts with its neighbors in name order. Try every starting
position. Advance one position every 10 ms. Take the first eligible
neighbor and the next one as helper. Skip peers marked dead. A probe
waits 3 ms for a direct answer. Its deadline is 10 ms from the start.
Each desk sets an alarm 20 ms after it first suspects a peer. Each
sender gets three tries per report and two slots per packet. A lost
packet costs one try for each report it carries.

### How fast does news of the crash travel?

In `crash` and `quiet`, the three desks each have three starting
positions. That's 27 runs. The first miss comes at the same time in
each matching pair. In `quiet` we give packets no room for gossip.
Each desk must miss C on its own. All three mark C dead by 32 ms in
one run. With gossip, that happens in 19 runs.

The first desk suspects C at its first miss and marks C dead 20 ms
later. Count a local expiration when a desk's own alarm fires. In 13
of the `crash` runs only two alarms fire. The third desk hears that
C is dead before its own alarm comes due.

How much of that was gossip? In `relay`, only A can pick C. B and D
each have two starting positions. In all 12 runs, the news reaches
both within 2 ms of A's miss. In `silent` we take away the gossip
slots again. B and D never hear about C.

### What if everyone is alive?

All four desks run now. Try all 81 combinations of starting positions.
In `well` every hop takes 1 ms. In `cut`, drop every packet from C to A.
Leave A's route to C open. A and C each get help on four probes per run.
Every probe gets an answer before its deadline.

In `pause` all links work. Stop A's event loop at 1 ms and wake it at
36 ms. Count each local change to `suspect` or `dead`, including a
change learned from a neighbor. Three desks marking A dead counts as
three false deaths. Where does the fourth come from?

Find `swim2 pause 2 0 0 0` in `.lake/swim.replay`. The four offsets
belong to A through D. The trace numbers the desks 0 through 3. Each
SWIM `send` and `drop` line ends with the [packet bytes](./wire.md) in hex.

| Time | What happened |
| --- | --- |
| 0 ms | A pings D. Everyone else pings A. |
| 1 ms | D sends its ACK in packet 4. A is asleep. |
| 10 ms | B, C and D suspect A. |
| 30 ms | All three mark A dead. |
| 36 ms | A runs its timer 33 ms late and suspects D. Then it reads packet 4. |
| 37 ms | D hears the suspicion and raises its incarnation to 1. |
| 41 and 51 ms | B and C learn about 1. No copy reaches A. |
| 56 ms | A marks D dead. |

Measure from A's wake to the moment the peer A missed raises its
incarnation. In this run D takes 1 ms. How soon does A hear about it?

Check all twelve remote rows against the owners' latest incarnations.
In 68 runs the rows catch up within 35 ms of waking and stay current
through the end of the run. In 13 runs a live peer still appears dead
at 120 ms. An ordinary ACK cannot clear a suspicion. A needs the
[refutation](./reports.md#which-report-wins).

## When can the views catch up?

Assume honest peers with fixed identities. After the last fault, the
hosts must run their timers and keep sampling eligible peers fairly.
Live peers need working paths and enough time to complete probes.
Each suspicion about a live peer needs a path to that peer. To prevent
a false death, its refutation must reach each observer before the
observer marks it dead.

A path needs packets traveling the right way with room for the news
while the sender still has copies. A working link alone gives no such
promise. These counts cover the listed schedules. SWIM gives each host
a local view. Only the [voting protocol](../protocols/membership.md)
can change the voter list.

[The C++ host][host] jumps to the next event. It runs due timers in desk
order, delivers queued packets in send order and starts new probes last.
It skips probes due during a pause. [The Lean host][delays] visits every
millisecond. Both call [the same detector step][desk]. [The Python checker][check]
predicts each event and packet with its own queue and encoder. [The measurement
script][measure] compares all three traces before counting. Change one ACK
in the replay file and run the last command again to find the first difference.

[host]: https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/swim/schedule.cpp
[desk]: https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/swim/SwimDesk.lean
[delays]: https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/swim/Delays.lean
[check]: https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/swim/reference.py
[measure]: https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/swim/measure.py
