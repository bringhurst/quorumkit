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
