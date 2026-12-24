---
sidebar_label: Elect yourself in C++
---

# An election you can't lose

Ada wants to name the Moon Steve. Our shop has one computer, A, with
peer ID `"a"`. To accept the order it needs a leader. As luck would
have it, A is the entire electorate.

With the [SDK installed](../how-to/build-and-test.md#install-the-library),
make a directory called `first` in the repository root. Save the program
below as `first/main.cpp`. It borrows the tests' in-memory disk, so the
Moon gets its old name back when the program exits.

Before you run it, guess what number the `printf` will print. Count how
many times we call `Submit`.

```cpp
#include <cstdio>
#include <memory>

#include "memory_storage.hpp"
#include "quorumkit/raft/driver.hpp"

int main() {
  using namespace quorumkit::raft;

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

The driver comes from the SDK. Our borrowed disk lives in `tests/support/`.
Give the shop both in `first/CMakeLists.txt`:

```cmake
cmake_minimum_required(VERSION 3.24)
project(Moon LANGUAGES C CXX)
find_package(QuorumKit CONFIG REQUIRED)
add_subdirectory(../tests/support support)

add_executable(moon main.cpp)
target_link_libraries(moon PRIVATE QuorumKit::Raft quorumkit_test_support)
```

From the repository root, point CMake at the SDK and run the shop:

```sh
cmake -S first -B build/first -DCMAKE_PREFIX_PATH="$HOME/.local/quorumkit"
cmake --build build/first
./build/first/moon
```

```text
2: The Moon is now called Steve.
```

## Hang on. Two?

We submitted **one** command. So what took the first spot in the log?
Look at the call to `Tick` just before `GetView`.

We gave `Tick` the exact time the election timer would ring. A votes
for itself, wins 100% of the vote, and opens its term with a **no-op**.
That's a real log entry with no order for the shop to fill. It takes
index 1. Our callback prints only data entries, so the first thing we
see is Ada's order at index 2.

A can also commit that order all by itself. By the time `Submit`
returns, the callback has already printed Steve. That's a pretty good
turnaround for a dollar.

Try running the program again with `{{"a", "b", "c"}, {}}` as the
initial voters. This time it exits with status 1 and prints nothing.
A can't win on its own, and nobody has delivered a single message to
B or C. Let's [follow the request that B needs to hear](../explanation/architecture-overview.md).
