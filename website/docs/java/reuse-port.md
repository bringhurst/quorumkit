---
sidebar_label: 'Java: Reuse a port'
description: Give D the port where C answered a SWIM ping. Deliver C's last reply and reopen its Raft store on a new port.
---

# Who answered on C's old port?

Alice pings the ferry from desk A. The reply from C reaches her inbox.
Before she opens it, C shuts down. Bob starts D on the same port.

Alice pings D. Now she opens the inbox. Which reply can finish the
probe? Can D vote in C's place on the permit count?

## Run the handoff

Use the [Java build tools](./first-order.md#open-for-business) and
[TLS tools](./first-order.md#three-voters-in-separate-processes).
Run [AddressTest][cases] from `api/java/`:

```sh
./gradlew test --rerun -Ptransport=true -Pswim=true --info \
  --tests org.quorumkit.transport.AddressTest
```

One JVM runs the desks on loopback. Each desk has its own key and
certificate. The host controls the list of names, certificates and
ports. The desks can stop and restart with their files intact.
Raft and TLS use real time. The test sets the time in milliseconds
for each [SWIM event](./probe.md).

| Desk | SWIM node | Raft peer in `permits` |
| --- | --- | --- |
| A | 31 | `a` |
| B | No detector | `b` |
| C | 47 | `c` |
| D | 88 | `d` |

## Leave one ACK in the queue

C has answered eight suspicions. Each time, C raises its incarnation
and puts the new number on the reply. A sees C alive at 8. A late
copy of the suspicion at 7 leaves that [report](../swim/reports.md)
in place.

At 80 ms A pings C again. C answers at 81 ms. A's TLS thread queues
the [packet](../swim/wire.md) with the sender it authenticated, 47.
The thread that opened A's detector runs the timer at 90 ms before
it reads the queue. Look for these events under
`anAckKeepsItsSenderAcrossAChangeOfAddress`:

```text
90 ms: 31 probed 47: MISSED
90 ms: 31 sees 47 SUSPECT at incarnation 8
100 ms: 31 probed 47: MISSED
101 ms: 88 sees 47 SUSPECT at incarnation 8
102 ms: 31 probed 88: DIRECT
140 ms: 31 sees 47 DEAD at incarnation 8
142 ms: 88 probed 31: DIRECT
142 ms: 88 sees 47 DEAD at incarnation 8
```

Why the second miss? A opens a fresh [TLS listener][tls] with C's
certificate on file. Bob puts D's name and certificate in the roster
at C's old port. A still expects C. The handshake fails before D
gets a packet. A's second miss leaves the first alarm due at 140 ms.

A closes the listener and binds again to load D's certificate.
At 100 ms A pings 88. At 101 ms A finally reads the queued ACK
from 47. The probe of 88 keeps its timer. D answers at incarnation
zero. That reply finishes the probe at 102 ms.

D first hears about A's suspicion on the ping at 101 ms. Its own
50 ms wait runs to 151 ms. Why does D mark C dead at 142 ms?
A's timer ran out at 140 ms. A passed the news to D on its next ACK.

## Who can vote?

[The permit counter][permits] started with A. Alice added B and C.
C saved a snapshot with seven permits and closed. A and B issued two
more permits. A saved a snapshot with nine. All three stores were
closed during the probes.

Bob tries to open C's store as `d`, then as `c` in the `inspections` group.
Both attempts fail. Raft also refuses to bootstrap over C's store
or reopen an empty directory. Keep C's files and check the group,
peer and directory after a failed [reopen](./restart.md).

D opens its own store as a learner. With B and C offline, A's wait
for leadership times out. The permit count needs two votes from `a`,
`b` and `c`. D's answer to a ping earns it no vote.

Give C a new port in the Raft roster. Keep its key and reopen its
store as `c` in `permits`. A local read on C shows seven. Start A with
the new roster. A has the newer log and can [win C's vote][vote].
Once the two can exchange packets in time, A sends its snapshot.

C calls `readAtLeast` with the receipt for the last permit. It returns
nine. Alice issues one more permit. C reads ten and A confirms ten with
a quorum. D still reads zero.

Try the same recovery with `-Pswim=true` omitted. The case
`onlyCMayReopenItsStore` checks the same receipts and voter list.
To give D a vote, ask the leader for a [membership change](./membership.md).

[cases]: https://github.com/bringhurst/quorumkit/blob/master/api/java/src/test/java/org/quorumkit/transport/AddressTest.java
[permits]: https://github.com/bringhurst/quorumkit/blob/master/api/java/src/test/java/org/quorumkit/transport/PermitCount.java
[tls]: https://github.com/bringhurst/quorumkit/blob/master/api/java/src/main/java/org/quorumkit/transport/Tls.java
[vote]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/Vote.lean
