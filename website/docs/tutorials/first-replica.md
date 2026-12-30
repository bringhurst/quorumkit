---
sidebar_label: C++
description: Elect a leader and correct a name in C++. Run one Raft driver in memory and three in separate processes.
---

import RaftSdk from '@site/src/components/RaftSdk.mdx'
import VoterKeys from '@site/src/components/VoterKeys.mdx'
import StopVoters from '@site/src/components/StopVoters.mdx'

# C++: Correct a Registry entry with Raft

Dave inspected a goose named Steve. On file 1042, the National Goose
Registry lists Dave in the box marked “Goose.” Alice needs to change
that name to Steve.

The north office runs the Registry on a single computer called A.
Only the Raft leader can accept Alice’s correction. A is the only
voter, so it wins the election by voting for itself.

## Getting started

<RaftSdk />

Build the [C++ examples][examples] against that SDK:

```sh
cmake -S api/cpp/examples/raft -B build/registry-cpp -DCMAKE_PREFIX_PATH="$PWD/build/sdk"
cmake --build build/registry-cpp
```

## One voter on one machine

[correction.cpp][correction] opens a [Raft driver][driver] and advances
the clock to the election. Alice submits one correction. Why does the
program expect to find it at index 2?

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
  std::string sign = "Dave";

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
  raft::ReplicaConfig config{.group_id = "registry", .local_peer = "a", .initial_voters = {{"a"}, {}}};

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
./build/registry-cpp/correction_cpp
```

```text
Before: Dave
After: Steve
```

### Hang on. Two?

`Tick` runs the election. A votes for itself, wins and opens its term
with a **no-op**. It takes index 1 and leaves Dave on the sign.
Alice's correction goes at index 2. As `apply` changes the sign, it
prints both the name it found and the one it leaves behind.

By the time `Submit` returns, `apply` has already printed Steve.
How much of that depends on A being the only voter? Give `initial_voters` the value
`{{"a", "b", "c"}, {}}`. Rebuild and run again. A needs a second vote.
Nobody has delivered a single message to B or C. The program exits with
status 1 and prints nothing.

## Three voters in separate processes

Give B and C their own copies of [peer.cpp][peer]. Each copy opens a
[Raft peer][handle] with the same C++ driver and a log on disk.
`Peer::Create` gives the caller a voter that closes when it goes out of
scope. `Connect` opens its TLS listener. `Step` waits for a message or
a timer and applies newly committed entries. Which process will submit
Alice's correction?

```cpp
// When does this voter put Steve on the sign for file 1042?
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

  std::string sign = "Dave";
  auto apply = [&](raft::AppliedData entry) { sign = std::move(entry.data); };

  auto peer = raft::Peer::Create({"registry", argv[1], argv[2], apply}, {"a", "b", "c"});
  peer.Connect(argv[3], 500ms);

  std::optional<raft::LogPosition> proposal;
  while (sign == "Dave") {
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

  // The other offices may still need this voter to learn the commit.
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
./build/registry-cpp/peer_cpp a "$registry/log-a" "$registry/a" "$registry/running" & a=$!
./build/registry-cpp/peer_cpp b "$registry/log-b" "$registry/b" "$registry/running" & b=$!
./build/registry-cpp/peer_cpp c "$registry/log-c" "$registry/c" "$registry/running" & c=$!
```

```text
a: Steve
b: Steve
c: Steve
```

Any voter can win. Once the leader is ready, it proposes Steve and
needs one other voter to save the entry before it can commit. Each voter
calls `apply` when it learns of the commit. The callback owns the command
and moves the name to the sign.

Even the first voter to print Steve keeps answering requests. The 50 ms
wait gives it a chance to notice when you ask it to stop.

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
`raft::Peer::Reopen({"registry", local, directory, apply})`. Raft reads the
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
command in `apply` before replying to Alice. A voter can replay that
command after a restart. Keep the printer outside the callback.

If the leader loses power just after it replies to Alice, can the voter
that still lists Dave as a goose [win the election](../raft/index.md)?
Follow [one request around the event loop](../reference/library.md) to
see how B's vote reaches A.

Is the printer still answering? [Run a SWIM probe](../swim/cpp.md)
on your event loop and ask another desk to help.

[examples]: https://github.com/bringhurst/quorumkit/tree/master/api/cpp/examples/raft
[peer]: https://github.com/bringhurst/quorumkit/blob/master/api/cpp/examples/raft/peer.cpp
[handle]: https://github.com/bringhurst/quorumkit/blob/master/api/cpp/include/quorumkit/raft/peer.hpp
[driver]: https://github.com/bringhurst/quorumkit/blob/master/api/cpp/include/quorumkit/raft/driver.hpp
[correction]: https://github.com/bringhurst/quorumkit/blob/master/api/cpp/examples/raft/correction.cpp
[disk]: https://github.com/bringhurst/quorumkit/blob/master/api/cpp/include/quorumkit/raft/volatile_storage.hpp
