---
sidebar_label: C++
description: Elect a leader and apply the first order in C++. Run one Raft driver in memory and three in separate processes.
---

import RaftSdk from '@site/src/components/RaftSdk.mdx'
import VoterKeys from '@site/src/components/VoterKeys.mdx'
import StopVoters from '@site/src/components/StopVoters.mdx'

# C++: Rename the Moon with Raft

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
We call `Submit` once. Why does the program check for index 2?

```cpp
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <system_error>
#include <utility>

#include "quorumkit/raft/driver.hpp"
#include "quorumkit/raft/volatile_storage.hpp"

namespace raft = quorumkit::raft;

int main() {
  std::string sign = "Moon";
  auto apply = [&](uint64_t, const raft::LogEntry& entry) {
    // The leader opens its term with an entry that leaves the sign alone.
    if (entry.kind == raft::EntryKind::kData) {
      std::cout << "Before: " << sign << '\n';
      sign = entry.data;
      std::cout << "After: " << sign << '\n';
    }

    return std::error_code{};
  };

  // The driver owns storage. Keep the bytes alive until the driver closes.
  raft::MemoryDisk disk;
  auto storage = std::make_unique<raft::VolatileStorage>(disk);
  raft::ReplicaConfig config{.group_id = "moon", .local_peer = "a", .initial_voters = {{"a"}, {}}};

  std::error_code error;
  auto driver = raft::Driver::Open(config, {}, std::move(storage), {}, 0, apply, error);

  if (!driver) {
    std::cerr << error.message() << '\n';
    return 1;
  }

  // No other voters can send packets. Jump to A's election deadline.
  const auto now = driver->NextDeadline().value();
  raft::ReplicaView view;
  if (driver->Tick(now) || driver->GetView(view)) {
    return 1;
  }

  raft::LogPosition position;
  if (driver->Submit(now, view.term, "Steve", position)) {
    return 1;
  }

  return position.index == 2 && sign == "Steve" ? 0 : 1;
}
```

<span id="run-the-shop"></span>

```sh
./build/moon/moon
```

```text
Before: Moon
After: Steve
```

### Hang on. Two?

`Tick` runs the election. A votes for itself, wins and opens its term
with a **no-op**. That entry takes index 1. Ada's order takes index 2.
The callback prints the sign before and after it applies the order.

A can commit an order all by itself. By the time `Submit` returns,
`apply` has already printed Steve. Try giving `initial_voters` the value
`{{"a", "b", "c"}, {}}`. Rebuild and run again. A needs a second vote.
Nobody has delivered a single message to B or C. The program exits with
status 1 and prints nothing.

## Three voters in separate processes

Give B and C their own copies of [peer.cpp][peer]. Each copy opens a
[Raft peer][handle] with the same C++ driver and a log on disk.
`Peer::Create` gives the caller a voter that closes when it goes out of
scope. `Connect` opens its TLS listener. `Step` waits for a message or
a timer and applies any new orders. Which process will submit Ada's order?

```cpp
#include "quorumkit/raft/peer.hpp"

#include <chrono>
#include <exception>
#include <filesystem>
#include <iostream>
#include <optional>
#include <string>
#include <utility>

namespace raft = quorumkit::raft;
using namespace std::chrono_literals;

int main(int argc, char** argv) try {
  if (argc != 5) {
    return 1;
  }

  std::string sign = "Moon";
  auto apply = [&](raft::AppliedData order) { sign = std::move(order.data); };
  auto peer = raft::Peer::Create({"moon", argv[1], argv[2], apply}, {"a", "b", "c"});

  peer.Connect(argv[3], 500ms);

  std::optional<raft::LogPosition> proposal;
  while (sign == "Moon") {
    // A failed start can leave this voter waiting for a majority.
    if (!std::filesystem::exists(argv[4])) {
      return 1;
    }

    const auto status = peer.GetStatus();
    if (status.leader_ready && !proposal) {
      proposal = peer.Propose(status.term, "Steve");
    }

    peer.Step();
  }

  std::cout << argv[1] << ": " << sign << std::endl;

  while (std::filesystem::exists(argv[4])) {
    peer.Step(50ms);
  }

  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
```

<VoterKeys />

```sh
./build/moon/peer_cpp a "$shop/log-a" "$shop/a" "$shop/running" & a=$!
./build/moon/peer_cpp b "$shop/log-b" "$shop/b" "$shop/running" & b=$!
./build/moon/peer_cpp c "$shop/log-c" "$shop/c" "$shop/running" & c=$!
```

```text
a: Steve
b: Steve
c: Steve
```

Any voter can win the election. The ready leader proposes Steve.
Two voters can commit the order. Each voter calls `apply` when it learns
the commit. The callback owns the order and moves the name to the sign.
The 50 ms wait lets each voter check for shutdown as it serves the others.

<StopVoters />

## Use the driver in your own program

Link your C++20 target to the installed SDK:

```cmake
find_package(QuorumKit CONFIG REQUIRED)
target_link_libraries(my_app PRIVATE QuorumKit::Raft)
```

The first example keeps the vote and log on an [in-memory disk][disk].
Open another driver on that disk to simulate a restart. Exiting the process
loses the log. Give a live voter its own [durable store](../reference/storage.md).
Keep the driver on one thread and pass it a monotonic clock in milliseconds.

Link `QuorumKit::RaftPeer` for the second example. Create each voter
once. After a restart, start with a fresh sign and call
`raft::Peer::Reopen({"moon", local, directory, apply})`. Raft reads the
voters from disk. If you use `Snapshot`, add a `restore` callback after
`apply` on every open. A failed callback stops the peer and passes the
exception back to you. Check the failure before reopening the directory.

For TLS, [enroll each voter](../raft/processes.md#connect-a-voter-over-tls)
and call `Connect` before the first event. Give each exchange enough time
for a handshake, the disk write and a reply.

For a custom transport, skip `Connect` and `Step`. Call `TakeRequests()`
after opening and after each event. Each request owns its bytes. Keep its ticket until `Complete()`
gets a reply or a timeout. Pass the sender from the authenticated link
to `Receive()` and `Complete()`. A reply leaves `Receive()` after the
application catches up. Call `Tick()` by `GetStatus().deadline_ms`.

`Propose` gives you a position. Wait for the matching term, index and
order in `apply` before handing out a receipt. A voter can replay that
order after a restart. Keep the printer outside the callback. Follow
[one request around the event loop](../reference/library.md) to see how
B's vote reaches A.

Is the printer still answering? [Run a SWIM probe](../swim/cpp.md)
on your event loop and ask another desk to help.

[examples]: https://github.com/bringhurst/quorumkit/tree/master/api/cpp/examples/raft
[peer]: https://github.com/bringhurst/quorumkit/blob/master/api/cpp/examples/raft/peer.cpp
[handle]: https://github.com/bringhurst/quorumkit/blob/master/api/cpp/include/quorumkit/raft/peer.hpp
[driver]: https://github.com/bringhurst/quorumkit/blob/master/api/cpp/include/quorumkit/raft/driver.hpp
[moon]: https://github.com/bringhurst/quorumkit/blob/master/api/cpp/examples/raft/moon.cpp
[disk]: https://github.com/bringhurst/quorumkit/blob/master/api/cpp/include/quorumkit/raft/volatile_storage.hpp
