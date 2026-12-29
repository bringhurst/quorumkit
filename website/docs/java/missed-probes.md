---
sidebar_label: 'Java: Missed probes'
description: Delay a fee after a missed ping. Follow the votes and the inspection notice on the same clock.
---

# Can C vote after a missed probe?

Alice needs C's vote to record a $3 fee. Her desk has just marked C
suspect. Bob can see the printer at C turning out receipts.

Give the other desks a head start of 5 ms. Alice puts the fee request
in her outbox. Before it leaves, C answers a second ping. Would you
send the request early?

Run [the till and sign cases][hints] and [the printer cases][printer]
from `api/java/` with the [Java build tools](./correction.md#getting-started):

```sh
./gradlew test -Pswim=true \
  --tests org.quorumkit.registry.HintTest --tests org.quorumkit.registry.ProbeTest
```

Each case runs in one JVM on a virtual clock. The launcher gives each
[SWIM detector](./probe.md) its own port and node ID. The host looks
up the desk for each voter in its group. For example, C runs SWIM
node 47, voter 1 in the two-desk till and voter `c` in the printer
group. Desks and node IDs stay fixed for each run.

## One broken link

Drop SWIM packets from A to C. Give each hop 1 ms. A waits 3 ms and
asks B to [try C](../swim/index.md). B gets the answer back to A at
7 ms. Now let C try A without a helper. What does C see?

| Time | What happens |
| ---: | --- |
| 10 ms | C pings A. The ping arrives. The reply gets lost. |
| 20 ms | C suspects A and sends the suspicion on its next ping. |
| 21 ms | A raises its incarnation to 1. A pings B with the news. |
| 22 ms | B pings C with A's new incarnation. |
| 23 ms | C sees A alive again. |
| 30 ms | C times out on its probe of incarnation 0. Its row for A stays at 1. |

The data links work both ways. At 20 ms A and C each queue a data
packet for the other. C gets A's packet at 21 ms. A gets C's at 26 ms.
Only C suspected its destination when it queued the packet.

[ProbeLinks][links] uses the same rule for scripted observations and
real probes. It ignores future reports and reports older than the
last one on that link. Repeated suspicions get one 100 ms window,
starting at the first observation. Then packets go out at once.
An `ALIVE` report or 100 ms of silence lets the next suspicion start
a new window.

<span id="which-arrives-first-the-name-or-the-sale" />

## Which arrives first, the name or the fee?

Start a fresh run. A has prepared a [Paxos](../paxos/index.md) ballot
with C. Cut the probe link at 100 ms with a ping in flight. Keep the
data links open. Follow `cRefutesWhileTheFeeIsWaiting`:

1. At 110 ms A suspects C. Alice files the $3 fee. A schedules the
   packet for 115 ms. Restore the probe link and ping C again.
2. At 112 ms A gets C's answer at incarnation 1. Bob writes `Steve`
   to the [ABD sign](../abd/index.md). The write finishes at 114 ms.
3. C gets the fee at 116 ms. A gets C's vote at 117 ms and applies
   the fee once. C’s answer helped the board update pass the fee in
   the queue. The fee kept its original send time.

Now reverse the outage. In `bothDesksRefuteDuringTheDataOutage` both
desks answer their probes. A new fee and a read wait for the data
links to heal. After a retry the fee takes 2 ms. The read needs two
trips, one to find `Steve` and one to copy it back.

## Count the votes after a split

Split four desks into A and B on one side and C and D on the other.
Let every desk probe every other desk once. After the 50 ms grace
period each pair lists the other two desks as dead. A fee, a new
prepare and both sign reads all need three desks. All four operations
wait. Once the links heal, C retries its prepare and recovers the fee.

Try five desks with [Flexible Paxos](../paxos/grid.md). Give A four
promises before the split. A and B can choose a fee with two votes.
When C comes back, B can finish a majority sign read. B needs D as
well to get four promises for its own ballot.

## What if A fell behind?

A suspects B at 110 ms and C at 120 ms. D answers another probe at
121 ms, just as A goes to sleep. A wakes at 181 ms. The probe result
records both the 130 ms deadline and the time A ran the timer. A also
processes two overdue alarms and marks B and C dead.

A still sends the fee and the sign change to C. Both finish at
188 ms. The first suspicion of C sets the end of the delay window
at 220 ms. A's next fee takes 2 ms. The sign read returns `Steve`
with the original write tag at 224 ms.

## Fill the probe queue

Use seed 42 for the three Raft voters in `receipts`. Run the same
shift twice. In the second run, pause C's detector for 50 ms and
leave its voter running. A, B, D and E ping C every 10 ms. Follow
`aFullProbeQueueCannotDelayTheReceipt`:

| Time | What happens |
| ---: | --- |
| 542 ms | A leads in term 1. The four desks start probing. |
| 582 ms | Sixteen pings are waiting. The next four drop. Alice requests a print. |
| 592 ms | C wakes. Its port can send four replies per millisecond. It drops twelve replies. |
| 598 ms | Alice gets her receipt for entry 2. |
| 602 ms | A marks C dead. |
| 641 ms | C has applied entry 2. Crash the voter and reopen its disk. |
| 756 ms | The leader's quorum read returns one print. |

All twenty probes miss. The [probe queue][network] has its own limits.
Raft draws its own packet delays and election timers. Both runs give
the same Raft delivery trace and receipt time. C reads the count at
Alice's position before and after the restart.

These times describe one schedule. A report gives Alice no right
to retire C or reuse its disk. To move a voter, [check the group's
membership](./membership.md) and [plan the drain](./window.md).
What if [C loses power](./power-cut.md) before you can start?

[hints]: https://github.com/bringhurst/quorumkit/blob/master/api/java/src/test/java/org/quorumkit/registry/HintTest.java
[printer]: https://github.com/bringhurst/quorumkit/blob/master/api/java/src/test/java/org/quorumkit/registry/ProbeTest.java
[links]: https://github.com/bringhurst/quorumkit/blob/master/api/java/src/test/java/org/quorumkit/registry/ProbeLinks.java
[network]: https://github.com/bringhurst/quorumkit/blob/master/api/java/src/test/java/org/quorumkit/registry/ProbeNetwork.java
