---
sidebar_label: Flexible Paxos
---

# Flexible Paxos

Flexible Paxos lets you choose different quorums for preparing a
ballot and accepting a value. Every prepare quorum must share a voter
with every accept quorum. Use this to make routine writes cheaper or
to plan which outages the group can survive.

## What if A and D share a power cord?

The Registry has six desks for the [inspection berth drawing](./index.md).
Put A, B and C upstairs. Put D, E and F downstairs. Each power cord
runs through the ceiling to the desk above it.

Either floor can promise. Either desk on a cord needs the other desk's
vote to complete that column. A whole column can choose the winner.

```text
A  B  C
D  E  F
```

Pull the plug on AD. Can B finish the drawing? Can B start a new
ballot? Now plug D back in and unplug B. Can C do both?

Run this from the repository root:

```sh
lake build QuorumKit.Paxos.Families
lake env lean --run lean/examples/paxos/Grid.lean
```

```text
Closed AD: prepare=false accept=true
Closed AB: prepare=true accept=true
Closed ABC: prepare=true accept=false
some { ballot := 2, value := "Alice" }
```

BE and CF survive the first outage. Each floor lost a desk. The
second outage leaves DEF and CF. Losing the whole top floor leaves
one way to prepare and no way to choose a winner.

Look at [the last drawing][grid]. B and E saved Alice at ballot 1.
The next proposer asks DEF at ballot 2. Only E reports Alice. What makes that
one answer enough? Every floor meets every pair. E's vote rules out
an empty slot. Try adding AB to the pairs. DEF could miss both votes.

This is the grid in [Flexible Paxos, §4.3, Figure 3b][flex] with six
desks. The [Lean rule][families] lists each minimal set as a mask.
A is bit zero. AD is `1 + 8`. Keep the masks in increasing order and
leave out supersets. Each phase allows 1 to 64 masks over the same 1 to
64 peers. `Families.intersect` finds a common voter in any two sets of
answers that pass their respective phases.

[Check all 64 outages][grid-tests]. The calculation asks which voting
sets survive. A decision also needs a live proposer with a prepared ballot,
working disks and delivery of the required packets. A driver that saves
its own vote needs the proposer's disk even when another pair votes.
Try named sets in Lean, C, [the C++ log](./takeover.md#can-d-run-the-drawing)
or [the Java simulation](../java/grid.md).

## Can two different columns choose different names?

[Replay two ballots][columns] with `lake build HistoryTests.Columns`.
A gets promises from ABC and saves Alice at ballot 1. BE chooses Alice.
Then E takes over at ballot 5. E draws Bob. Ask DEF for promises and
look at the vote E reports to itself. E has to propose Alice. Now CF
can choose Alice without either of the first two votes on its disks.

What if F sends the same promise twice? E has bits 4 and 5. It still
needs bit 3 for D. [`family_prepared_mask`][masks] checks the bits
against the names on the promises. `family_learned_mask` does the
same for votes. B and E set bits 1 and 4, giving `2 + 16 = 18`.
That completes a column. [`Family.Run.chosen_mask`][accepted] traces
both replies to A's vote for Alice at that ballot and slot.

[Follow the saves][family-proof] into `Family.Run.protects`. Every
accept comes from an owner who saved the proposal. Each prepare
reports real disk images. E's promise links the second proposal to the
first choice. `Protected.preserves` follows those links back through
as many ballots as it takes. `Family.Run.agreement` shows that any
two choices for one slot in the run agree.

This proof assumes honest voters, one owner per ballot, authentic
messages, durable saves and a fixed policy. A restart leaves the last
saved image in place. The model lets the owner pick genuine promises
separately for each slot. It makes no timing or progress guarantee.

## What if E has already erased the vote?

[Run the drawing again][columns]. This time E saves Alice's receipt in a
checkpoint through slot one before answering the prepare. DEF now
reports three empty vote tables. Where can E put Bob?

E's reply closes slot one. E starts with the saved result. The
first free slot is two, for the next crossing. Follow [the recovery proof][family-recovery]
from `Mirrors.install` through `Mirrors.promise` to `Mirrors.issue`.
Every successful save has a matching step in the full log. Above the
greatest reported cut, the replies give exactly the votes that the
full log would show. A delayed reply carries its own cut.

The proof assumes each checkpoint came from applying a consecutive
chosen prefix. `Printed.same_cut` shows why desks agree on the
result at the same cut. Both start with the same state and run the
same deterministic rule.

## Can we check the masks another way?

On three peers there are seven nonempty sets of voters. A prepare
table can include or skip each set. That gives 128 tables. Pair each
one with each of the 128 accept tables. How many pairs will pass?

```sh
cmake -S tests -B build/drawing
cmake --build build/drawing --target paxos_grid_c
./build/drawing/paxos_grid_c
```

```text
three doors: 129 legal pairs of 16384
six doors: prepare=15 accept=37 both=13
```

[Open the C test][grid-c]. Remove empty tables and tables with redundant
sets. Send some desks upstairs and the rest downstairs. Can the top
floor prepare while the bottom floor chooses a name? Reject that
policy. Try all eight splits. Compare the result with the check in
`quorumkit_paxos_families_create`.

For six desks the test returns to the two rows and three
columns. Of 64 possible outages, 15 leave a row, 37 leave a column and
13 leave both. The [C interface][families-c] copies the tables once.
Use `quorumkit_paxos_families_prepared` to check who answered. Gather
their complete reports. `quorumkit_paxos_families_select` picks a peer
for each slot. `select_family_command` in [the lookup proof][family-lookup]
checks that copying from that peer gives the proposed command. Destroy
the handle on the same thread when the group closes.

[masks]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/History/Mask.lean
[accepted]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/History/Accepted.lean
[family-recovery]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/History/FamilyRecovery.lean
[grid-c]: https://github.com/bringhurst/quorumkit/blob/master/tests/c/paxos/grid.c
[families-c]: https://github.com/bringhurst/quorumkit/blob/master/api/c/include/quorumkit/paxos.h
[family-lookup]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/History/Native.lean
[columns]: https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/Columns.lean
[family-proof]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/History/Families.lean
[grid]: https://github.com/bringhurst/quorumkit/blob/master/lean/examples/paxos/Grid.lean
[families]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/Families.lean
[grid-tests]: https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/Grid.lean
[drawing]: https://github.com/bringhurst/quorumkit/blob/master/lean/examples/paxos/Drawing.lean
[flex]: https://arxiv.org/abs/1608.06696
