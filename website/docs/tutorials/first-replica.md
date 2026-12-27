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
[Raft peer][handle] with the same C++ driver and a log on disk.
`Peer::Create` gives the caller a voter that closes when it goes out of
scope. [The pipe helper][pipes] runs timers and delivers packets.
Which process will submit Ada's order?

```cpp
#include "quorumkit/raft/peer.hpp"

#include <exception>
#include <iostream>
#include <optional>
#include <string>
#include <utility>

#include "pipes.hpp"

namespace raft = quorumkit::raft;

int main(int argc, char** argv) try {
  if (argc != 3) {
    return 1;
  }

  std::string sign = "Moon";
  auto apply = [&](raft::AppliedData order) { sign = std::move(order.data); };
  auto peer = raft::Peer::Create({"moon", argv[1], argv[2], apply}, {"a", "b", "c"});

  shop::Pipes pipes;
  std::optional<raft::LogPosition> proposal;
  while (sign == "Moon") {
    const auto status = peer.GetStatus();
    if (status.leader_ready && !proposal) {
      proposal = peer.Propose(status.term, "Steve");
    }

    pipes.Step(peer);
  }

  pipes.Report(peer, argv[1], sign);
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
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

Any voter can win the election. The ready leader proposes Steve.
Two voters can commit the order. Each voter calls `apply` when it learns
the commit. The callback owns the order and moves the name to the sign.
The launcher collects all three names, stops the voters and removes the
temporary logs.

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
once. After a restart, start with a fresh sign and call
`raft::Peer::Reopen({"moon", local, directory, apply})`. Raft reads the
voters from disk. If you use `Snapshot`, add a `restore` callback after
`apply` on every open. A failed callback stops the peer and passes the
exception back to you. Check the failure before reopening the directory.

Take outgoing calls with `TakeRequests()` after opening and after each
event. Each request owns its bytes. Keep its ticket until `Complete()`
gets a reply or a timeout. Pass the sender from the authenticated link
to `Receive()` and `Complete()`. A reply leaves `Receive()` after the
application catches up. Call `Tick()` by `GetStatus().deadline_ms`.

`Propose` gives you a position. Wait for the matching term, index and
order in `apply` before handing out a receipt. A voter can replay that
order after a restart. Keep the printer outside the callback. Follow
[one request around the event loop](../reference/library.md) to see how
B's vote reaches A.

[examples]: https://github.com/bringhurst/quorumkit/tree/master/api/cpp/examples/raft
[peer]: https://github.com/bringhurst/quorumkit/blob/master/api/cpp/examples/raft/peer.cpp
[handle]: https://github.com/bringhurst/quorumkit/blob/master/api/cpp/include/quorumkit/raft/peer.hpp
[pipes]: https://github.com/bringhurst/quorumkit/blob/master/api/cpp/examples/raft/pipes.hpp
[driver]: https://github.com/bringhurst/quorumkit/blob/master/api/cpp/include/quorumkit/raft/driver.hpp
[moon]: https://github.com/bringhurst/quorumkit/blob/master/api/cpp/examples/raft/moon.cpp
[disk]: https://github.com/bringhurst/quorumkit/blob/master/tests/support/memory_storage.hpp
