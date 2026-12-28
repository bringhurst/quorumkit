---
sidebar_label: Where to put a copy
description: Choose three stores, then pull the plug on one host.
---

# Do three disks give Bo three copies?

A has two free disks. B has one. Pull A's plug and the shop loses two
copies together. Ask for three **hosts**. The shop has to wait for one
more host with room to hold the segment.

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

Run `python3 -B tests/simulation/storage/test_stores.py`. The
[checker](https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/storage/test_stores.py)
tries every triple on six disks. It checks 63 partial inventories and
2,048 combinations of full disks and hosts under maintenance. It tries
three policies and two rankings for each inventory. Read [the failure
on A](https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/Placement.lean)
to see what happens if we count store IDs alone.

See [CRUSH](https://www.usenix.org/legacy/event/osdi06/tech/weil.html)
for placement rules and [the ring](ring.md) for how the shop assigns
keys to groups. Changing the writer need not move a single key.
