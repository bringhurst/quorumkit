---
sidebar_label: A split at zero
description: Follow key 14 through a split and count the keys that change groups on a join.
---

# Who owns zero?

Bob has two applications for the west district. The Registry has just
divided it in half. The notice gives the new boundary as **zero**.

Lay out sixteen keys in a ring. A key's position is its **token**.
The west office serves `[12,4)`. Start at 12 and count clockwise.
Stop just before 4.

```text
12 13 14 15 | 0 1 2 3 | 4 5 6 7 8 9 10 11
    high        low          rest
```

One application goes to key 14. The other goes to zero. Can Bob
still put them in the same envelope?

The **range map** tells Bob which replica group serves each range.
The voters in that group agree on updates. Run [the split](https://github.com/bringhurst/quorumkit/blob/master/lean/examples/sharding/Districts.lean)
from the repository root:

```sh
lake build QuorumKit.Sharding.History
lake env lean --run lean/examples/sharding/Districts.lean
```

```text
after a split:
key 14: group 9 owns [12,0)
key 0: group 10 owns [0,4)
key 4: group 8 owns [4,12)
four ranges on two groups:
key 1: group 7 owns [0,4)
key 9: group 7 owns [8,12)
adding a fifth group:
arcs: moved 40, loads [16, 16, 16, 16, 16]
modulo: moved 64, loads [16, 16, 16, 16, 16]
rendezvous: moved 20, loads [9, 14, 19, 18, 20]
```

Zero goes with the range that **starts** there. Send key 14 to group 9
and zero to group 10. Key 4 was never in west. It stays with group 8.

## What does a shard name?

In the second map, groups 7 and 8 take turns around the ring.
Group 7 serves two ranges. Put its three replicas on A, B and C.
How many shards is that? The answer depends on what you count.

| Design | What it counts |
| --- | --- |
| MongoDB | A [shard](https://www.mongodb.com/docs/manual/core/sharded-cluster-shards/) is a replica set. It can hold many [chunks](https://www.mongodb.com/docs/manual/core/sharding-data-partitioning/), each covering a range of shard keys. |
| [Bigtable, §§2 and 5.2](https://static.googleusercontent.com/media/research.google.com/en//archive/bigtable-osdi06.pdf) | A tablet covers a range of ordered row keys. One tablet server can manage many tablets. |
| [Dynamo, §4.2](https://www.allthingsdistributed.com/files/amazon-dynamo-sosp2007.pdf) | A virtual node gives a physical node a position on the ring. A physical node can hold several positions. |
| Partitioned log | A partition orders records by offset. Several replicas can store the same partition. |

In QuorumKit, count **two ranges**, **one replica group** and **three
replicas** for group 7. Each start token plays the role of a virtual
node in this example. `RangeMap.equal` takes a group ID for each
position. `[7, 8, 7, 8]` puts group 7 at tokens 0 and 8.

Splitting a range changes the map. [Moving a replica](stores.md)
changes which host holds a copy. [Rolling a segment](seal.md) starts
another piece of the same ordered log. A service can do each of these
on its own.

## How do three groups divide 16 keys?

Give the first group the spare key. The cuts fall at 0, 6, 11 and 16.
The last cut wraps to zero. With one group the only row is `[0,0)`.

[Partition](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Sharding/Partition.lean)
computes a row from its number. Pick any count from one through the number
of keys. [The proof](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Sharding/History/Partition.lean)
shows that every key has one owner and widths differ by at most one.
When the size divides evenly, every cut agrees with `RangeMap.equal`.

## Check a lookup in an existing index

[This C++ index](https://github.com/bringhurst/quorumkit/blob/master/api/cpp/examples/sharding/lookup.cpp)
sorts rows by their exclusive ends. `[8,0)` sorts first. Ask for key 14.
The search runs off the end and returns to the first row. Check membership
there. A gap in the cache can leave 14 with no row.

Run both examples from the repository root with a C++20 compiler and
[Elan](https://github.com/leanprover/elan):

```sh
mkdir -p build
c++ -std=c++20 api/cpp/examples/sharding/lookup.cpp -o build/lookup
build/lookup

lake build QuorumKit.Sharding.History
lake env lean --run lean/examples/sharding/Lookup.lean
```

Each program prints `All keys and ranges agree on five maps.`
Replace `Index::Lookup` and `Index::Overlaps`
with calls to your index. Return a missing result for a gap. List each hit
once in order of exclusive end. The test walks the keys to find the first
wrong answer.

[The proof](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Sharding/History/Index.lean)
covers every ring size in the Lean model. It assumes disjoint rows sorted
by end and unsigned comparisons. The C++ test checks those five inputs.
Review how the index orders keys and handles a missing iterator when you
connect the model to your code.

## What makes the map complete?

[An arc](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Sharding/Arc.lean)
includes its start and stops just before its end. `[15,0)` owns 15
alone. `[0,0)` makes a full turn. Use `none` for an empty selection.
Give the end to both neighbors and the first two groups both get zero.

[Check each pair](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Sharding/History/Arc.lean)
for overlap by testing each start against the other arc. `split_keys`
shows that every key in the parent belongs to exactly one child.
`halves` checks the widths. `rejoin` recovers the parent.

[Bob's cache](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Sharding/Map.lean)
can have gaps. `Cache.unique` and `Cache.lookup_iff` show that a hit
names the only row covering the key in that cache. A committed map
also needs a chain of ends back to the first token. Imagine a missing
key. Number the tokens starting just after it. Each row moves forward
in that order. How could the last one get back to the start?
[RangeMap.covers](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Sharding/History/Map.lean)
uses that argument. `outside_split` checks the other rows.

After the build, use [uv](https://docs.astral.sh/uv/getting-started/installation/)
to run `uv run --locked pytest tests/simulation/storage/test_arcs.py`.
The test walks all 256 arcs on the 16-key ring and compares all 65,536
ordered pairs. It also walks a two-key ring and checks seven endpoints
on a 64-bit ring, including the largest key and zero.

## How much work moves?

Moving one replica changes no key assignments. Try adding a group.
The last part of the example routes one request for each of 80 keys.
Groups 2, 5, 7 and 8 start with 20 keys each under equal division.
Group 11 joins.

[Compare three choices](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Sharding/Selection.lean).
Redrawing equal arcs moves 40 keys. Dividing the key by the group
count and using the remainder as an index moves 64. Both give each
group 16 keys here. Rendezvous scores each key and group together.
The highest score wins. The smaller group ID wins a tie. Only the 20
keys that pick 11 move. The busiest group gets 11 more keys than the
quietest. These counts describe this one input.

[The stability proof](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Sharding/History/Selection.lean)
needs the same score function on both sides of the join. Two old
groups keep their relative rank. Bob can now address his envelopes.
[Can the old writer still accept one?](routes.md)
