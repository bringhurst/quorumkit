---
sidebar_label: C++
description: Open a Raft driver in C++, elect a leader and apply the first order in the log.
---

# C++: Where did the first log entry go?

Ada wants to name the Moon Steve. Our shop has one computer, A. To
accept the order A needs a leader. A is the entire electorate.

Open a [Raft driver][driver] and advance the clock to the election.
We call `Submit` once. What index will `apply` print?

```cpp
#include <cstdint>
#include <iostream>
#include <memory>
#include <system_error>
#include <utility>

#include "memory_storage.hpp"
#include "quorumkit/raft/driver.hpp"

namespace raft = quorumkit::raft;

int main() {
  auto apply = [](uint64_t index, const raft::LogEntry& entry) {
    if (entry.kind == raft::EntryKind::kData) {
      std::cout << index << ": The Moon is now called " << entry.data << ".\n";
    }

    return std::error_code{};
  };

  raft::test::Disk disk;
  auto storage = std::make_unique<raft::test::MemoryStorage>(disk);
  raft::ReplicaConfig config{.group_id = "moon", .local_peer = "a", .initial_voters = {{"a"}, {}}};

  std::error_code error;
  auto driver = raft::Driver::Open(config, {}, std::move(storage), {}, 0, apply, error);

  if (!driver) {
    std::cerr << error.message() << '\n';
    return 1;
  }

  const auto now = driver->NextDeadline().value();
  raft::ReplicaView view;
  if (driver->Tick(now) || driver->GetView(view)) {
    return 1;
  }

  raft::LogPosition position;
  return driver->Submit(now, view.term, "Steve", position) ? 1 : 0;
}
```

## Run the shop

Install [the native build tools](../how-to/build-and-test.md). From the
root of the checkout on Linux or macOS, build the SDK and [moon.cpp][moon]:

```sh
cmake -S . -B build -DBUILD_TESTING=OFF -DCMAKE_INSTALL_LIBDIR=lib
cmake --build build --parallel 4
cmake --install build --prefix "$PWD/build/sdk"

cmake -S api/cpp/examples/raft -B build/moon -DCMAKE_PREFIX_PATH="$PWD/build/sdk"
cmake --build build/moon
./build/moon/moon
```

```text
2: The Moon is now called Steve.
```

## Hang on. Two?

`Tick` runs the election. A votes for itself, wins and opens its term
with a **no-op**. That entry takes index 1. Our callback prints only
data entries, so the first thing we see is Ada's order at index 2.

A can commit an order all by itself. By the time `Submit` returns,
`apply` has already printed Steve. Try giving `initial_voters` the value
`{{"a", "b", "c"}, {}}`. Rebuild and run again. A needs a second vote.
Nobody has delivered a single message to B or C. The program exits with
status 1 and prints nothing.

## Use the driver in your own program

Link your C++20 target to the installed SDK:

```cmake
find_package(QuorumKit CONFIG REQUIRED)
target_link_libraries(my_app PRIVATE QuorumKit::Raft)
```

The example borrows an [in-memory disk][disk] from the tests. Its log
lasts until the program exits. Give a live voter its own [durable store](../reference/storage.md).
Keep the driver on one thread and pass it a monotonic clock in milliseconds.

In a larger group, `Submit` gives you a position. Wait for the matching
order in `apply` before handing out a receipt. A voter can replay that
order after a restart. Keep the printer outside the callback. Follow
[one request around the event loop](../reference/library.md) to see how
B's vote reaches A.

[driver]: https://github.com/bringhurst/quorumkit/blob/master/api/cpp/include/quorumkit/raft/driver.hpp
[moon]: https://github.com/bringhurst/quorumkit/blob/master/api/cpp/examples/raft/moon.cpp
[disk]: https://github.com/bringhurst/quorumkit/blob/master/tests/support/memory_storage.hpp
