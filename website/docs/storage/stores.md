---
sidebar_label: Where to put a copy
description: Choose three stores, then pull the plug on one host.
---

# Can Bob count three disks as three copies?

The Registry has three empty disks for Bob's district. Two are in
the same machine at the north office. The third is at the front desk.
Pull one plug at the north office. How many copies can Bob still read?

Ask for three **hosts**. With two disks on A and one on B, the writer
has to wait for another machine with room to hold the segment.

[Selection](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Placement/Selection.lean)
checks the inventory first. A store ID must be unique and all stores on
one host must agree on its location and maintenance state. Set a minimum
number of racks and zones. Rack 1 in zone 2 and rack 1 in zone 3 count
separately. Each store needs enough free bytes, a positive weight and
a host open for work.

Try stores in score order. A tie goes to the smaller store ID. Take the
first legal combination. The first store in that list gets the data
writer. The metadata voters elect their own leader. If no combination
works, check the policy, inventory, space, host count or spread across
failure domains reported by `select`.

## Check an assignment from another allocator

A contractor offers disks 10, 12 and 11. Look up each disk in the
inventory the contractor used. The north office has 10 and 11. The
front desk has 12. The ferry has a spare, 13. Would you accept 13, 11
and 12 in that order?

Run `lake build HistoryTests.Placement`. Find `policy.legal` in
[the test](https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/Placement.lean).
It takes the actual store records. The first list fails the host check.
The second passes and puts the writer on the ferry. Check the policy,
inventory and ID lookup before using this test. A later inventory
could put the same disk number in a different machine.

## Give C a second ticket

[Place 256 groups](https://github.com/bringhurst/quorumkit/blob/master/lean/examples/placement/Stores.lean)
on four hosts in four zones. Start each draw with seed 41, the group,
the store and a ticket number. The random order uses one ticket per
store. Weighted rendezvous takes the highest score among a store's
tickets. Give C two tickets. Who gets the most writers?

```sh
lake build QuorumKit.Placement.History
lake env lean --run lean/examples/placement/Stores.lean
```

```text
random: writers [65, 67, 60, 64], copies [194, 197, 197, 180]
weighted: writers [44, 56, 105, 51], copies [183, 187, 235, 163]
```

Count each placement against the same starting inventory. C wins 105
writers with two tickets. The gap between the busiest and quietest
hosts rises from 7 to 61 writers for this input. The [safety proof](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Placement/History/Selection.lean)
works for any score. It checks membership, space and spread. It makes
no prediction about load.

## How much moves when D joins?

Suppose we started with just A, B and C. Each group needed all three
hosts. Now add D and use the two rankings above. How many bytes does
D need to fetch if each copy takes eight bytes?

Read the last number in each `copies` list. D gets 180 copies with
one ticket per store, or 1,440 bytes. Giving C a second ticket cuts
D's share to 163 copies, or 1,304 bytes. These are the bytes of data
that have to reach D. A change of writer alone can cost zero copies.

Use [uv](https://docs.astral.sh/uv/getting-started/installation/) to run
`uv run --locked pytest tests/simulation/storage/test_stores.py`. The
[checker](https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/storage/test_stores.py)
tries every triple on six disks. It checks 63 partial inventories and
2,048 combinations of full disks and hosts under maintenance. It tries
three policies and two rankings for each inventory.

See [CRUSH](https://www.usenix.org/legacy/event/osdi06/tech/weil.html)
for placement rules and [the ring](ring.md) for how the Registry assigns
keys to groups. Changing the writer need not move a single key.

## Who got the last spare?

[Reserve D](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Placement/Repair.lean)
for group 7. Save the plan in D's capacity slot. Group 8 also needs D.
It has to wait. A single allocator orders the claims and charges D
until the published assignment takes over the charge.

Start D as a learner. Copy through the committed index. Add D, then
remove C. Each change goes through a joint entry and a final entry.
Try losing each voter, host or zone in turn. Count **both** majorities
at each joint entry. Try replacing A with D in A's zone. Each group of
three survives the loss of that zone. The group of four loses two votes.

[Cut power](https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/Repair.lean)
at each membership save. Reopen the journal on a fresh planner. Read the
slot and a quorum-confirmed group view. Raft can finish a joint change
before the planner returns. Check the operation and exact final view.
Save the receipt for one or both entries before starting the next change.
A change of term or an unexpected index needs a new review. Replaying
the voter names alone misses an intervening change.

[The proof](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Placement/History/Repair.lean)
assumes the allocator serializes reservations and the group compares
the view again on admission. Here each membership entry takes the next
index. The host saves the operation ID on the learner, checks the copy
and keeps the journal on durable storage. See [Raft §6](https://raft.github.io/raft.pdf)
for the joint change.

[Give the replacement the old address](exchange.md). Now deliver a
request to delete the old copy. Which disk gets it?
