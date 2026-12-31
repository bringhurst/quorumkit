---
sidebar_label: Find a file in five languages
description: Route a single key and a range of keys through the same partition map.
---

# Who has file 1042?

A complete partition map gives each key one owner. A cache can miss.

Dave calls Alice at the National Goose Registry. His name appears in the
box for the goose on file 1042. He inspected Steve. Alice needs to correct
that file and check the forms through 1046 for the same mistake.

The Registry uses the file number as an unsigned 64-bit key. A row in
its map names a range, a replica group and the assignment epoch for that
range. Alice lost her connection during a map refresh. Only the last
row made it into her cache.

| First key | Exclusive end | Group | Assignment epoch |
| --- | --- | --- | --- |
| 0 | 1042 | 5 | 1 |
| 1042 | 1046 | 7 | 2 |
| 1046 | 0 | 9 | 2 |

Can Alice use group 9 for the correction? Which groups should she contact
once she has the full map?

## Build the SDK

Start at the root of a QuorumKit checkout on Linux or macOS with
[Elan](https://github.com/leanprover/elan), CMake 3.24 or newer, a C11
compiler and a C++20 compiler. Run these commands, then pick one language.
Stay in the same shell at the checkout root.

```sh
sdk="$PWD/build/route-sdk"
cmake -S . -B build/route-native -DBUILD_TESTING=OFF -DCMAKE_INSTALL_LIBDIR=lib
cmake --build build/route-native --parallel 4
cmake --install build/route-native --prefix "$sdk"
```

Each program starts with the two views Alice received. It looks up 1042
in the cache, tries the complete map and finds the owners of `[1042,1047)`.
All the data is in memory. You can [compare the answers](#which-groups-answer)
without running a server.

## C

The index copies the input. A point lookup borrows an entry until you
free the index. A range query writes into your array and returns the total
number of matches. Here three slots cover every possible hit.

```c
// Can Alice send the correction for file 1042 to group 9?
#include <inttypes.h>
#include <stdio.h>

#include "quorumkit/sharding.h"

int main(void) {
  const quorumkit_row rows[] = {{{0, 1042}, 5, 1}, {{1042, 1046}, 7, 2}, {{1046, 0}, 9, 2}};

  // The cache has only the last row. Fetch the map on a miss.
  quorumkit_ring* cache;
  if (quorumkit_ring_create(&rows[2], 1, false, &cache) != QUORUMKIT_RING_OK) {
    return 1;
  }

  puts(quorumkit_ring_lookup(cache, 1042) ? "Cache hit" : "Cache miss");
  quorumkit_ring_destroy(cache);

  quorumkit_ring* map;
  if (quorumkit_ring_create(rows, 3, true, &map) != QUORUMKIT_RING_OK) {
    return 1;
  }

  // The lookup borrows one row. The range query copies at most three.
  const quorumkit_row* owner = quorumkit_ring_lookup(map, 1042);
  printf("File 1042: group %" PRIu64 "\n", owner->group);

  quorumkit_row hits[3];
  const size_t count = quorumkit_ring_overlaps(map, (quorumkit_range){1042, 1047}, hits, 3);
  quorumkit_ring_destroy(map);

  for (size_t i = 0; i < count; ++i) {
    printf("Contact group %" PRIu64 "\n", hits[i].group);
  }
}
```

Build `api/c/examples/sharding/route.c` with `QuorumKit::ShardingC`:

```sh
cmake -S api/c/examples/sharding -B build/route-c -DCMAKE_PREFIX_PATH="$sdk"
cmake --build build/route-c
build/route-c/route_c
```

## C++

`Ring` owns the index. Each result holds a copy of the matching row.
`Ring::Complete` throws `std::invalid_argument` if it finds a gap.

```cpp
// Can Alice send the correction for file 1042 to group 9?
#include <array>
#include <iostream>
#include <span>

#include "quorumkit/sharding.hpp"

using quorumkit::sharding::Ring;
using quorumkit::sharding::Row;

int main() {
  const std::array rows{Row{{0, 1042}, 5, 1}, Row{{1042, 1046}, 7, 2}, Row{{1046, 0}, 9, 2}};

  // The cache has only the last row. Fetch the map on a miss.
  const auto cache = Ring::Cache(std::span(rows).last(1));
  std::cout << (cache.Lookup(1042) ? "Cache hit\n" : "Cache miss\n");

  const auto map = Ring::Complete(rows);
  std::cout << "File 1042: group " << map.Lookup(1042).value().group << '\n';

  for (const auto& hit : map.Overlaps({1042, 1047})) {
    std::cout << "Contact group " << hit.group << '\n';
  }
}
```

Build `api/cpp/examples/sharding/route.cpp` with `QuorumKit::Sharding`:

```sh
cmake -S api/cpp/examples/sharding -B build/route-cpp -DCMAKE_PREFIX_PATH="$sdk"
cmake --build build/route-cpp --target route_cpp
build/route-cpp/route_cpp
```

## Java

Use JDK 25. Save this as `Route.java` at the checkout root. Every bit of
a `long` belongs to the key. For example, `-1L` is the key just before
zero. Use `Long.compareUnsigned` when sorting keys in Java.

```java
import java.util.List;
import org.quorumkit.sharding.Range;
import org.quorumkit.sharding.Ring;
import org.quorumkit.sharding.Row;

class Route {
  public static void main(String[] args) {
    var rows =
        List.of(
            new Row(new Range(0, 1042), 5, 1),
            new Row(new Range(1042, 1046), 7, 2),
            new Row(new Range(1046, 0), 9, 2));

    // The cache has only the last row. Fetch the map on a miss.
    try (var cache = Ring.cache(List.of(rows.getLast()))) {
      System.out.println(cache.lookup(1042).isEmpty() ? "Cache miss" : "Cache hit");
    }

    try (var map = Ring.complete(rows)) {
      var owner = map.lookup(1042).orElseThrow();
      System.out.println("File 1042: group " + owner.group());

      for (var hit : map.overlaps(new Range(1042, 1047))) {
        System.out.println("Contact group " + hit.group());
      }
    }
  }
}
```

Build the client JAR and let `java` compile and run the file:

```sh
(cd api/java && ./gradlew shadowJar)
java --enable-native-access=ALL-UNNAMED -Djava.library.path="$sdk/lib" \
  -cp api/java/build/libs/quorumkit-all.jar Route.java
```

## Python

Install [uv](https://docs.astral.sh/uv/getting-started/installation/).
The client takes Python integers from zero through `2**64 - 1` as keys.
The `with` blocks free each index. You can keep the rows you read.

```python
"""Can Alice send the correction for file 1042 to group 9?"""

from quorumkit.sharding import Range, Ring, Row

rows = [
    Row(Range(0, 1042), 5, 1),
    Row(Range(1042, 1046), 7, 2),
    Row(Range(1046, 0), 9, 2),
]

# The cache has only the last row. Fetch the map on a miss.
with Ring(rows[-1:], require_complete=False) as cache:
    print("Cache miss" if cache.lookup(1042) is None else "Cache hit")

with Ring(rows) as index:
    owner = index.lookup(1042)
    assert owner is not None
    print(f"File 1042: group {owner.group}")

    for hit in index.overlaps(Range(1042, 1047)):
        print(f"Contact group {hit.group}")
```

Install the client in a new environment and run `route.py`:

```sh
uv venv --python '>=3.11' build/route-python
uv pip install --python build/route-python/bin/python ./api/python
suffix=so
if [ "$(uname)" = Darwin ]; then
  suffix=dylib
fi
export QUORUMKIT_NATIVE="$sdk/lib/libquorumkit_native.$suffix"
build/route-python/bin/python api/python/examples/route.py
```

## Rust

Use Rust 1.85 or newer. `lookup` borrows one row from the index.
`overlaps` copies its results into a vector.

```rust
//! Can Alice send the correction for file 1042 to group 9?
use quorumkit::sharding::{Error, Range, Ring, Row};

fn main() -> Result<(), Error> {
    let rows = [
        Row {
            range: Range::new(0, 1042),
            group: 5,
            generation: 1,
        },
        Row {
            range: Range::new(1042, 1046),
            group: 7,
            generation: 2,
        },
        Row {
            range: Range::new(1046, 0),
            group: 9,
            generation: 2,
        },
    ];

    // The cache has only the last row. Fetch the map on a miss.
    let cache = Ring::cache(&rows[2..])?;
    match cache.lookup(1042) {
        None => println!("Cache miss"),
        Some(_) => println!("Cache hit"),
    }

    let map = Ring::complete(&rows)?;
    let owner = map.lookup(1042).expect("a complete map covers every key");
    println!("File 1042: group {}", owner.group);

    for hit in map.overlaps(Range::new(1042, 1047)) {
        println!("Contact group {}", hit.group);
    }
    Ok(())
}
```

Give the linker and the program the path to the installed libraries.
Run `api/rust/examples/route.rs`:

```sh
export LIBRARY_PATH="$sdk/lib"
case "$(uname)" in
  Darwin) export DYLD_LIBRARY_PATH="$sdk/lib" ;;
  Linux) export LD_LIBRARY_PATH="$sdk/lib" ;;
esac
cargo run --locked --manifest-path api/rust/Cargo.toml --example route
```

## Which groups answer?

All five programs print:

```text
Cache miss
File 1042: group 7
Contact group 9
Contact group 7
```

The cached row starts at 1046. Alice gets the complete map and finds
1042 at the start of group 7's range. The correction goes to group 7.
The receiving group must still check the [assignment epoch](./routes.md)
before accepting the write.

File 1046 belongs to group 9. The range lookup returns each row once,
ordered by its exclusive end. Zero comes first. Try changing the query
end to 1046. Only group 7 should appear.

[The ring proof](./ring.md#check-a-lookup-in-an-existing-index) relates
an index ordered by end key to a scan. The SDK uses the compiled Lean
range rules. The C code copies and sorts rows, checks the map and searches
it. The proof assumes a sorted, disjoint input. The host must obtain a
consistent map and refresh its cache when an assignment changes.

Each process exits after printing its answer. No voter or map file
survives. Remove the `build/route-*` directories you created and your
copy of `Route.java` when you finish.

## Can the old office start serving again?

A stopped assignment stays closed across elections and restarts. Each
SDK checks a route against the row, the group's current term and a stop
bit. The host reads those values from the receiving group's committed
state. It must serialize that check with the write. Removing a row from
the directory leaves the old office's disk untouched.

[Try a merge](https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/PartitionStops.lean)
on a 16-key ring. The north office handles `[12,0)`. The south office
handles `[0,4)`. The coordinator loses power after the north office saves
its stop. Can the south office still take a correction at key 1?

```sh
lake build HistoryTests.PartitionStops
```

`partialMerge` checks that the south office can take the correction.
Key 14 has no writer. In `oneGroup` a single group owns both ranges.
It votes once on the merge. It still has to stop each range separately.

This model takes the decision before the first local stop. A commit
obliges the coordinator to finish the move. A new coordinator finds
the [next missing
stop](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Sharding/Handoff.lean)
by reading the operation and both groups' logs. After both stops, seal
the source data, verify the copy and publish the map. Each new owner saves
its grant before accepting requests.

`transferred` loses the reply after every save during a split, a merge
and a move to the archive. At the end, four old grants remain on disk.
Only group 10 can write keys 14 and 1. The neighbor still serves key 5.

[Run.ownership](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Sharding/History/Handoff.lean)
counts every installed grant, including those absent from the current map.
[Run.reserved and Run.fence_origin](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Sharding/History/Reservation.lean)
connect publication to the original assignments and each group's stop.
The model assumes the host authenticates the decision and reads the latest
committed state of each group. The SDK leaves that work to the host.
