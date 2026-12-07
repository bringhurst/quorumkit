# First replica

[Build the library](../how-to/build-and-test.md) and link your program to
`QuorumKit::QuorumKit`. Start with one voter and an empty store. Implement
[`Storage`](../reference/library.md#storage-and-recovery) for your host and
pass it to the driver. The same driver runs with more voters once the host
can send and receive messages.

```cpp
#include <cstdio>
#include <utility>

#include "quorumkit/driver.hpp"

std::error_code RunSingleVoter(std::unique_ptr<quorumkit::Storage> empty_store) {
  std::error_code error;
  auto driver = quorumkit::Driver::Open(
      {.group_id = "example", .local_peer = "a", .initial_voters = {{"a"}, {}}},
      {}, std::move(empty_store), {}, 0,
      [](uint64_t, const quorumkit::LogEntry& entry) {
        if (entry.kind == quorumkit::EntryKind::kData) {
          std::puts(entry.data.c_str());
        }

        return std::error_code{};
      },
      error);
  if (!driver) {
    return error;
  }

  const auto now = *driver->NextDeadline();
  if (auto error = driver->Tick(now)) {
    return error;
  }

  quorumkit::ReplicaView view;
  if (auto error = driver->GetView(view)) {
    return error;
  }

  quorumkit::LogPosition position;
  return driver->Submit(now, view.term, "hello", position);
}
```

`Tick` starts the election, writes the self vote, and commits a no-op.
`Submit` writes the proposal and commits it using the same quorum. The
apply callback prints `hello` before `Submit` returns.

A multi-voter host schedules `NextDeadline()` on its monotonic clock and
sends messages from `TakeRequests()` after each event. It completes each
request with the original token, including when a send fails or times out.
Report success to clients when their entries apply.
