---
sidebar_label: A late route
description: Delay a command, a reply and a batch across a split at zero.
---

# Does term 90 beat term 1?

Group 7 owns `[12,4)` at generation 5. Its leader at term 90 gets two
requests, one for key 14 and one for key 0. Delay both. [Split at
zero](ring.md) and give `[12,0)` to group 9 at term 1. Group 7 keeps
`[0,4)` with the same leader. Both halves now have generation 6.

Bo gets the old route last. Which request can the shop accept?

```sh
lake build QuorumKit.Sharding.History
lake env lean --run lean/examples/sharding/Routes.lean
```

```text
key 14: group 9, generation 6, term 1
old group: retry, same leader: retry
old reply confirms absence: false
mixed inventory: retry
new route: accepted, second delivery: duplicate
```

[The client](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Sharding/Routing.lean)
looks up a key and stamps the request with a group, generation and term.
`refresh` compares generations first. Only terms from the same group
and generation can settle a tie. A missing page or conflicting group
IDs at the same generation send Bo back to the metadata service.

## Stop the parent on disk

What if group 7 never hears the new advertisement? It could take another
order. Commit a stop in group 7 before either child starts. [Run the
split](https://github.com/bringhurst/quorumkit/blob/master/lean/examples/sharding/Routes.lean)
with that stop. Each range has an admission check called a gate.
The old gate now refuses all commands. Each child checks the group,
generation, term and key on every item. Regroup a rejected inventory
by current owner and ask each store for fresh reports.

Suppose group 7 also serves `[4,12)` at generation 5. The group,
generation and term match both ranges. `Gate.stop` checks the range
boundaries too. `other_range` proves the stop leaves the other gate
alone.

A request ID names the sender, its run and a sequence number. Use a
fresh run number on restart. Save the ID with the action. A second
delivery in that generation gets `duplicate`. An order that spans
generations needs its own [receipt](receipts.md).

[The proof](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Sharding/History/Routing.lean)
connects a child's admission to the unique row in the committed map.
An authenticated negative reply must match the request and a fresh
lookup at a read barrier. The group must read the applied data there.
An old reply tells Bo nothing about a later sale.

Try [skipping the generation check](https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/Routing.lean).
The delayed command for key 0 now goes through. Its leader, term and
key all match. Run `lake build HistoryTests.Routing` to check both rules.

## Can the shop check the handoff on a quiet day?

Run `lake build HistoryTests.Ownership`. The [recording](https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/Ownership.lean)
starts with group 7 serving keys 14 and 0. Each row names one key.
Record the durable stop, map commit and activation in service order.
Use the same operation ID and assignments in all three rows. Record
an accepted write when it enters the log. Its reply can come later.

[Replay](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/HistoryChecks/Ownership.lean)
checks the starting grants and every change. Two open writers for key
14 fail even with no calls. A write by group 7 after the move fails at
row 3, counting from zero. Record a lost stop as `gap`. The answer
`missing` leaves the handoff open. A customer with only replies lacks
the evidence for this check.

[The replay proof](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/HistoryChecks/Proofs/Ownership.lean)
checks each admission against the same `Ownership` contract as the gate
proof. The host must record every affected key and each change of grant.

Each group must order its changes, install each assignment once and
recover committed stops before serving. A split waits for a quorum in
the parent and the groups opening the children. See [Scatter, §4.3](https://sigops.org/sosp/sosp11/current/2011-Cascais/printable/02-glendenning.pdf).
