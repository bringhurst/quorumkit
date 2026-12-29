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
