#include <cassert>

#include "memory_storage.hpp"
#include "quorumkit/driver.hpp"

namespace quorumkit::test {
namespace {

const VoterConfiguration kVoters{.peers = {"a", "b", "c"}, .old_peers = {}};

std::unique_ptr<Driver> Open(Disk& disk, const std::string& peer) {
  const ReplicaConfig config{.group_id = "g", .local_peer = peer, .initial_voters = kVoters};
  const auto apply = [](uint64_t, const LogEntry&) { return std::error_code{}; };

  std::error_code ec;
  auto driver = Driver::Open(config, {}, std::make_unique<MemoryStorage>(disk), {}, 0, apply, ec);
  assert(driver && !ec);

  return driver;
}

void RejectUnreadableSnapshotBoundary() {
  Disk disk;
  disk.term_vote.term = 1;
  disk.log = {{.term = 1, .kind = EntryKind::kNoOp, .data = {}, .voters = {}},
              {.term = 1, .kind = EntryKind::kData, .data = "value", .voters = {}}};

  auto follower = Open(disk, "c");
  const protocol::SnapshotRequest offer{.route = {.group = "g", .from = "a", .to = "c"},
                                        .term = 1,
                                        .snapshot = {.position = {.term = 1, .index = 1}, .voters = kVoters}};

  SnapshotAdmission admission;
  const auto ok = [] { return std::error_code{}; };
  assert(!follower->BeginSnapshotInstall(1, offer, ok, admission));

  bool published = false;
  const auto publish = [&] {
    published = true;
    return std::error_code{};
  };

  const StagedInstall stage{.verify = [](const SnapshotMetadata&) { return std::error_code{}; },
                            .actions = {.publish = publish, .load = ok}};

  disk.unreadable_term = 1;
  protocol::SnapshotResponse reply{};
  const auto ec = follower->CompleteSnapshotInstall(2, std::get<uint64_t>(admission), &stage, reply);
  assert(ec == std::errc::illegal_byte_sequence);
  assert(!published && !reply.success);
  assert(disk.first == 1 && disk.log.size() == 2 && disk.log.back().data == "value");

  ReplicaView view;
  assert(follower->GetView(view) == ec);
}

}  // namespace
}  // namespace quorumkit::test

int main() { quorumkit::test::RejectUnreadableSnapshotBoundary(); }
