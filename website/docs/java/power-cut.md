---
sidebar_label: 'Java: Power cut'
description: Cut power to three Raft voters on one host. Follow the probes, the repair and the return of the printer.
---

# The ferry goes dark. Which voter can Alice move?

The east pier has one spare disk. The north office printer is down
for repairs. Now the lights go out on the ferry. Computer C stops
voting in three Raft groups at once.

Cross out C and printer `p`. Can Alice correct Dave's file? Can she
print a receipt? Which group could use the disk on D?

| Group | A | B | C | D | E |
| --- | --- | --- | --- | --- | --- |
| `ledger` | 1 | 2 | 3 | | |
| `inventory` | | 1 | 2 | 3 | |
| `receipts` | p | | q | | r |

Each group needs two of its own voters. A and B can save Steve.
B and D can count blank forms. E has one vote for printing. D already
votes in `inventory`. Its spare disk is in the east, a third zone
for `ledger` alongside A in the west and B in the north.

## Run the power cut

Use the [Java build tools](./first-order.md#open-for-business) in
`api/java/`. Run [the seven cases][cases] and look for the output of
`onePowerCutStopsThreeVoters`:

```sh
./gradlew test --rerun -Pswim=true --info --tests org.quorumkit.registry.ProbeFleetTest
```

Five [SWIM detectors](./probe.md) and three [simulated Raft groups](./groups.md)
share a virtual clock in one JVM. The launcher assigns each detector
a node ID. Node 47 is C. The table gives C's peer ID in each group.
The groups use seeds 42, 7 and 21 in table order. Here are the times
for this schedule:

```text
704 ms: ledger: Steve
788 ms: inventory: 7
59999 ms: ledger: wait, check the probe reports
60000 ms: inventory: wait, no spare in a third zone
60000 ms: ledger: add d in east, then remove c
60000 ms: receipts: wait, no quorum-confirmed membership
60388 ms: ledger: [[1, 2, 3], [1, 2, 3, 4], [1, 2, 4]]
60388 ms: ledger: added at 4, removed at 6
60388 ms: ledger on D: Steve
66511 ms: inventory on C: 7
66936 ms: receipts: 1
```

## What changes in one millisecond?

At time zero, stop C's three voters and drop pings from A and B to C.
Leave the reverse links open. A and B each try C every nine seconds,
starting at zero. Give each probe six seconds and no helpers. The
seven deadlines fall at 6, 15, 24, 33, 42, 51 and 60 seconds.

At 53,999 ms Alice [asks each leader](./fleet.md) for its voter list.
The printer uses up the rest of her six seconds. At 59,999 ms the
last two probes are still running. Each observer can account for
51 seconds of silence. One millisecond later both deadlines pass.
Alice runs [the planner](./placement.md) again with the same membership
reads and two fresh reports of a full minute of silence.

[ProbeLog][log] counts each desk's own misses. If A tells B about C,
Alice still has one witness. A gap of more than ten seconds between
deadlines starts a new run. A reply ends that desk's run. A higher
incarnation clears every desk's old readings about C. The planner ignores
readings over ten seconds old. SWIM's own suspicion timer runs for
90 seconds in this case.

## Who gave D a vote?

Alice approves just `ledger`, with no room for another failure during
the move. She [saves the plan and opens a journal](./window.md#what-did-ada-approve).
The controller asks the leader to confirm the voters again and checks the
latest readings before reserving D's disk.

D starts as learner `4`. The leader checks the term, configuration
index and voters when it admits each [change](./move.md). Raft catches
D up and commits the four-voter list at entry 4. With C down, all of
A, B and D must cooperate to get three votes. Alice checks the four
voters and the probe reports before asking to remove `3`. Entry 6
puts `1`, `2` and `4` in charge. The journal records both receipts.

D reads `Steve` at the removal receipt. Its inventory voter rejects that
receipt. C's inventory disk still holds zero. After power returns,
`inventory` reopens that disk and catches up to seven. C's printer
rejoins E and the first receipt prints. Leave C's old ledger disk in
place for [review](./review.md).

## What would stop the repair?

Try the other cases in the same class:

- At 70,000 ms the readings are ten seconds old. The next membership
  read takes 13 ms. The controller checks the ages again and refuses the slot.
- Change B's node ID from 12 to 88 in the roster. The new log ignores
  12's misses. On the original roster a fresh answer to E also stops repair.
- Restore the probe links during the reservation. C refutes the
  suspicion. Try again and let C refute it after learner startup.
  D stays a learner.
- Let C answer during catch-up. Raft finishes the promotion. The next
  check stops the removal. All four voters stay on the list.
- [Fill the probe queue](./missed-probes.md#fill-the-probe-queue) while
  A sleeps for 60,010 ms. Its ten-millisecond miss is a minute old.
  E can reach C. C's inventory voter still needs a snapshot to go from
  seven to nine.
- Isolate the ledger voters from one another. Let C answer both pings.
  No leader can confirm the voter list. The other groups keep working.

[cases]: https://github.com/bringhurst/quorumkit/blob/master/api/java/src/test/java/org/quorumkit/registry/ProbeFleetTest.java
[log]: https://github.com/bringhurst/quorumkit/blob/master/api/java/examples/org/quorumkit/registry/ProbeLog.java
