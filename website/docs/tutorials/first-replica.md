---
sidebar_label: Elect yourself in C++
---

# An election you can't lose

You're the entire electorate. Please vote responsibly.

[Build and install the SDK](../how-to/build-and-test.md#install-the-library).
From the repository root, make a directory called `first`. Save this as
`first/main.cpp`. We'll borrow the tests' in-memory disk. Its contents
last exactly as long as the program.

```cpp
#include <cstdio>
#include <memory>

#include "memory_storage.hpp"
#include "quorumkit/driver.hpp"

int main() {
  using namespace quorumkit;

  test::Disk disk;
  std::error_code ec;
  auto driver = Driver::Open(
      {.group_id = "moon", .local_peer = "a", .initial_voters = {{"a"}, {}}},
      {}, std::make_unique<test::MemoryStorage>(disk), {}, 0,
      [](uint64_t index, const LogEntry& entry) {
        if (entry.kind == EntryKind::kData) {
          std::printf("%llu: The Moon is now called %s.\n",
                      static_cast<unsigned long long>(index), entry.data.c_str());
        }

        return std::error_code{};
      },
      ec);

  if (!driver) {
    return 1;
  }

  const auto now = driver->NextDeadline().value();
  ReplicaView view;
  if (driver->Tick(now) || driver->GetView(view)) {
    return 1;
  }

  LogPosition position;
  return driver->Submit(now, view.term, "Steve", position) ? 1 : 0;
}
```

And this as `first/CMakeLists.txt`:

```cmake
cmake_minimum_required(VERSION 3.24)
project(Moon LANGUAGES C CXX)
find_package(QuorumKit CONFIG REQUIRED)
add_executable(moon main.cpp)
target_include_directories(moon PRIVATE ../tests)
target_link_libraries(moon PRIVATE QuorumKit::QuorumKit)
```

```sh
cmake -S first -B build/first -DCMAKE_PREFIX_PATH="$HOME/.local/quorumkit"
cmake --build build/first
./build/first/moon
```

```text
2: The Moon is now called Steve.
```

## Hang on. Two?

We submitted **one** command. Where'd the other one come from?

At the first deadline, `Tick` starts an election. A votes for itself,
wins 100% of the vote, and commits a no-op at index 1. The callback
prints only data entries. Steve gets index 2.

One voter is a majority here, so the callback runs before `Submit`
returns. Try adding `"b"` to the voter list. Now you need a second vote.
Time to [connect the network](../reference/library.md#replica-events)
and replace the toy disk with [durable storage](../reference/library.md#storage-and-recovery).
