---
sidebar_label: C++
description: Elect a leader and apply the first order in C++. Run one Raft driver in memory and three in separate processes.
---

import RaftSdk from '@site/src/components/RaftSdk.mdx'

# C++: Where did the first log entry go?

Ada wants to name the Moon Steve. Our shop has one computer, A. To
accept the order A needs a leader. A is the entire electorate.

## Getting started

<RaftSdk />

Build the [C++ examples][examples] against that SDK:

```sh
cmake -S api/cpp/examples/raft -B build/moon -DCMAKE_PREFIX_PATH="$PWD/build/sdk"
cmake --build build/moon
```

## One voter on one machine

In [moon.cpp][moon], open a [Raft driver][driver] and advance the clock to the election.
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

<span id="run-the-shop"></span>

```sh
./build/moon/moon
```

```text
2: The Moon is now called Steve.
```

### Hang on. Two?

`Tick` runs the election. A votes for itself, wins and opens its term
with a **no-op**. That entry takes index 1. Our callback prints only
data entries, so the first thing we see is Ada's order at index 2.

A can commit an order all by itself. By the time `Submit` returns,
`apply` has already printed Steve. Try giving `initial_voters` the value
`{{"a", "b", "c"}, {}}`. Rebuild and run again. A needs a second vote.
Nobody has delivered a single message to B or C. The program exits with
status 1 and prints nothing.

## Three voters in separate processes

Give B and C their own copies of [peer.cpp][peer]. Each copy opens a
[Raft peer][handle] with the same C++ driver and a log on disk. A
`unique_ptr` closes it on every return path. [The pipe helper][pipes]
drives the clock and delivers requests and replies. Which process
will submit Ada's order?

```cpp
#include <memory>
#include <vector>

#include "pipes.h"

int main(int argc, char** argv) {
  if (argc != 3) {
    return 1;
  }

  const char* voters[] = {"a", "b", "c"};
  quorumkit_raft_peer* raw;
  if (quorumkit_raft_peer_create("moon", argv[1], argv[2], voters, 3, shop_now(), &raw) != QUORUMKIT_RAFT_PEER_OK) {
    return 1;
  }

  const auto close = &quorumkit_raft_peer_close;
  std::unique_ptr<quorumkit_raft_peer, decltype(close)> peer(raw, close);
  shop_pipes pipes{};
  std::vector<uint8_t> sign;

  for (;;) {
    const auto event = shop_wait(&pipes, peer.get());

    if (event.kind == SHOP_LEADER) {
      const uint8_t name[] = "Steve";
      const quorumkit_raft_bytes order{name, sizeof(name) - 1};
      quorumkit_raft_log_position position;

      if (quorumkit_raft_peer_submit(peer.get(), shop_now(), event.term, order, &position) != QUORUMKIT_RAFT_PEER_OK) {
        return 1;
      }
    } else if (event.kind == SHOP_APPLY) {
      sign.assign(event.command.data, event.command.data + event.command.size);

      if (!shop_report(argv[1], {sign.data(), sign.size()})) {
        return 1;
      }
    } else {
      return event.kind == SHOP_STOP ? 0 : 1;
    }
  }
}
```

The [launcher](../raft/processes.md) starts `peer_cpp` three times on
one machine. It gives each process a name (`argv[1]`), a private
directory (`argv[2]`) and a pair of pipes. A power failure stops all three.

```sh
python3 api/python/examples/cluster.py ./build/moon/peer_cpp
```

```text
a: Steve
b: Steve
c: Steve
```

Any voter can win the election. The ready leader gets `SHOP_LEADER`
and proposes Steve. Two voters can commit the order. Each process
copies the command into `sign` on `SHOP_APPLY`, before the next call
to `shop_wait` can reuse the bytes. The launcher collects all three
names, stops the voters and removes the temporary logs.

## Use the driver in your own program

Link your C++20 target to the installed SDK:

```cmake
find_package(QuorumKit CONFIG REQUIRED)
target_link_libraries(my_app PRIVATE QuorumKit::Raft)
```

The first example borrows an [in-memory disk][disk] from the tests. Its log
lasts until the program exits. Give a live voter its own [durable store](../reference/storage.md).
Keep the driver on one thread and pass it a monotonic clock in milliseconds.
Link `QuorumKit::RaftPeer` for the second example. Create each voter
once. Use `quorumkit_raft_peer_reopen` to recover it after a restart.

In a larger group, `Submit` gives you a position. Wait for the matching
order in `apply` before handing out a receipt. A voter can replay that
order after a restart. Keep the printer outside the callback. Follow
[one request around the event loop](../reference/library.md) to see how
B's vote reaches A.

[examples]: https://github.com/bringhurst/quorumkit/tree/master/api/cpp/examples/raft
[peer]: https://github.com/bringhurst/quorumkit/blob/master/api/cpp/examples/raft/peer.cpp
[handle]: https://github.com/bringhurst/quorumkit/blob/master/api/c/include/quorumkit/raft/peer.h
[pipes]: https://github.com/bringhurst/quorumkit/blob/master/api/c/examples/raft/pipes.c
[driver]: https://github.com/bringhurst/quorumkit/blob/master/api/cpp/include/quorumkit/raft/driver.hpp
[moon]: https://github.com/bringhurst/quorumkit/blob/master/api/cpp/examples/raft/moon.cpp
[disk]: https://github.com/bringhurst/quorumkit/blob/master/tests/support/memory_storage.hpp
