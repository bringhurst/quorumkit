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

Save the policy, the inventory and the ordered store IDs at the time of
selection. Run [the checker](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Placement/Check.lean)
on that recording. A later inventory can put the same ID on a new host.

```lean
import QuorumKit.Placement.Check

open QuorumKit.Placement

def inventory : List Store := [
  ⟨10, ⟨1, 1, 1, false⟩, 8, 1⟩, ⟨11, ⟨1, 1, 1, false⟩, 8, 1⟩,
  ⟨12, ⟨2, 2, 1, false⟩, 8, 1⟩, ⟨13, ⟨3, 1, 2, false⟩, 8, 1⟩]

def policy : Policy := ⟨3, 2, 1, 8⟩

-- Give both north office disks the highest score.
def score (store : Store) : Nat := if store.host.id = 1 then 10 else 1

#eval (select policy inventory score).map (List.map Store.id)
#eval check policy inventory [10, 12, 11]
#eval (check policy inventory [13, 11, 12]).map (List.map Store.id)
```

Save this as `Check.lean`. Run `lake build QuorumKit.Placement.History`
and `lake env lean Check.lean`. The selector picks 10, 12 and 13. It
skips 11 because host 1 already has a copy. The checker names both
disks on host 1 in the first recording. It accepts the second recording
with 13 as the writer. Run `lake build HistoryTests.Placement` to compare
both answers with `policy.legal` on the actual store records.
[The proof](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Placement/History/Check.lean)
covers every legal assignment, including ones the selector would rank last.

<span id="give-c-a-second-ticket" />

## How much moves when D joins?

[Place 256 groups](https://github.com/bringhurst/quorumkit/blob/master/lean/examples/placement/Stores.lean)
on A, B and C. Each group has eight bytes per copy. Add D, then take A
out of service. Count the bytes copied to new stores at each step.

Start each draw with seed 41, the group, the store and a ticket number.
The random order uses one ticket per store. Weighted rendezvous gives C
two tickets and takes its higher score. The local rule gives each existing
copy a bonus of `2^32`. Every draw fits in 32 bits. Who gets a copy on D?

```sh
lake build QuorumKit.Placement.History
lake env lean --run lean/examples/placement/Stores.lean
```

```text
random, add D: writers [65, 67, 60, 64], copies [194, 197, 197, 180], moved 1440 bytes
random, lose A: writers [0, 98, 72, 86], copies [0, 256, 256, 256], moved 1552 bytes
weighted, add D: writers [44, 56, 105, 51], copies [183, 187, 235, 163], moved 1304 bytes
weighted, lose A: writers [0, 70, 122, 64], copies [0, 256, 256, 256], moved 1464 bytes
local, add D: writers [54, 70, 132, 0], copies [256, 256, 256, 0], moved 0 bytes
local, lose A: writers [0, 92, 164, 0], copies [0, 256, 256, 256], moved 2048 bytes
```

Read each list in host order, A through D. D gets 180 copies with
one ticket per store, or 1,440 bytes. Giving C a second ticket cuts
D's share to 163 copies, or 1,304 bytes. A change of writer alone can
cost zero copies.

The local rule leaves D idle until A fails. All 256 groups then need
a new copy. Try changing the bonus
and run the same workload again. Each group sees the same free space.
The host has to reserve space before using an assignment.

The [safety proof](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Placement/History/Selection.lean)
works for any score. It checks membership, space and spread. It makes
no prediction about load.

Use [uv](https://docs.astral.sh/uv/getting-started/installation/) to run
`uv run --locked pytest tests/simulation/storage/test_stores.py`. The
[checker](https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/storage/test_stores.py)
tries every triple on six disks. It checks 63 partial inventories and
2,048 combinations of full disks and hosts under maintenance. It tries
three policies and three rankings for each inventory. The triples that
Lean accepts must match the set Python found by enumeration.
[Disks 10 and 11](https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/Placement.lean)
share one power cord. Pull it and two copies go offline.

See [CRUSH](https://www.usenix.org/legacy/event/osdi06/tech/weil.html)
for placement rules and [the ring](ring.md) for how the Registry assigns
keys to groups. Changing the writer need not move a single key.

## Run the experiment in your own Lake project

Bob wants to change the score and keep the log guarantee for file 1042.
If two readers agree on the committed prefix and both saw the second
record, they must have read the same correction there.

Start in a clean QuorumKit checkout with Git and [Elan](https://github.com/leanprover/elan).
Lake uses the checkout as a Git remote. If you made a shallow clone,
run `git fetch --unshallow` first. Pin the commit you have open.
Lake will fetch that revision into the new
project, including the placement example. Keep this shell open.

```sh
repo=$(pwd -P)
rev=$(git rev-parse HEAD)
work=$(mktemp -d)
cp lean-toolchain "$work"
cd "$work"
cat > lakefile.toml <<EOF
name = "registry"
moreLeanArgs = ["-DwarningAsError=true"]

[[require]]
name = "quorumkit"
git = "file://$repo"
rev = "$rev"

[[lean_lib]]
name = "Audit"
EOF
lake update
```

Save this as `Audit.lean` in the new directory. The placement import
brings in the selector and its proofs. The log proof needs only the
[caller contract](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Specification/ReplicatedLog.lean).

```lean
import QuorumKit.Placement.History
import QuorumKit.Specification.ReplicatedLog

open QuorumKit.Specification

theorem same_correction (north south : List String) (first second : String)
    (agree : PrefixAgreement [north, south])
    (a : north[1]? = some first) (b : south[1]? = some second) : first = second := by
  -- Both readings cover offset one. Either office may have read further.
  exact agree.entries_agree (by simp) (by simp) a b
```

Build the proof. Copy the experiment into the project so you can edit
its score and rerun it. The first run should print the six lines above.

```sh
lake build Audit
cp .lake/packages/quorumkit/lean/examples/placement/Stores.lean .
lake env lean --run Stores.lean
```

Try changing `2^32` to `2^30`. How many bytes move when D joins?
When you're done, run `cd "$repo"` and `rm -rf "$work"`.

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
Save the log position of each entry before starting the next change.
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
