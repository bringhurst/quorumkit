// Which callers can get a reply when three queued writes share one save?
#include <array>

#include "driver_fixture.hpp"

namespace quorumkit::raft::test {
namespace {

using Proposal = Driver::Proposal;
constexpr std::array<Proposal, 3> kChanges{{{1, "Dave"}, {1, "Steve"}, {1, "filed"}}};

void AdmitTogether() {
  Disk disk;
  auto options = kTiming;
  options.max_entries_per_append = kChanges.size();
  options.max_bytes_per_append = 14;
  unsigned saves = 0;
  unsigned registered = 0;
  unsigned applied = 0;
  const auto apply = [&](uint64_t index, const LogEntry& entry) {
    if (entry.kind == EntryKind::kData) {
      // A single voter commits in the submit call. The host needs all
      // three callbacks in its table before it can look up the first.
      assert(registered == kChanges.size() && index == applied + 2);
      assert(entry.data == kChanges.at(applied).payload);
      ++applied;
    }

    return std::error_code{};
  };

  std::error_code ec;
  auto driver = Driver::Open(Config({"a"}), options, std::make_unique<MemoryStorage>(disk), {}, 0, apply, ec);
  assert(driver && !ec && !driver->Tick(40));
  disk.before_replace = [&] { ++saves; };

  LogPosition last{9, 99};
  const auto save = [&](LogPosition position) {
    assert(saves == 1 && disk.log.size() == 4 && applied == 0);
    assert(last.term == 1 && last.index == 4);
    assert(position.term == 1 && position.index == registered + 2);
    ++registered;
  };

  // Refusing the last command must leave index two free for Alice.
  auto wrong_term = kChanges;
  wrong_term.back().expected_term = 0;
  auto oversized = kChanges;
  oversized.back().payload = "checked";
  const std::array<Proposal, 4> too_many{{{1, ""}, {1, ""}, {1, ""}, {1, ""}}};
  assert(driver->SubmitBatch(41, {}, last, save) == std::errc::invalid_argument);
  assert(driver->SubmitBatch(41, wrong_term, last, save) == std::errc::operation_not_permitted);
  assert(driver->SubmitBatch(41, oversized, last, save) == std::errc::message_size);
  assert(driver->SubmitBatch(41, too_many, last, save) == std::errc::message_size);
  assert(!driver->SetReadOnly(true));
  assert(driver->SubmitBatch(41, kChanges, last, save) == std::errc::read_only_file_system);
  assert(!driver->SetReadOnly(false));
  assert(last.term == 9 && last.index == 99 && saves == 0 && registered == 0 && applied == 0);

  assert(!driver->SubmitBatch(42, kChanges, last, save));
  assert(saves == 1 && registered == 3 && applied == 3 && driver->AppliedIndex() == 4);
}

void LastAvailableIndex() {
  // A snapshot leaves room for the opening barrier and one correction.
  // Refuse a batch that would run past the last supported disk index.
  constexpr uint64_t base = INT64_MAX - 2;
  Disk disk;
  disk.term_vote.term = 1;
  disk.first = base + 1;
  const Startup startup{.find_snapshot =
                            [](std::optional<SnapshotMetadata>& snapshot) {
                              snapshot =
                                  SnapshotMetadata{.position = {1, base}, .voters = Config({"a"}).initial_voters};
                              return std::error_code{};
                            },
                        .prepare = {},
                        .load_snapshot = [](const SnapshotMetadata&) { return std::error_code{}; }};

  std::error_code ec;
  auto driver = Driver::Open(
      Config({"a"}), kTiming, std::make_unique<MemoryStorage>(disk), startup, 0,
      [](uint64_t, const LogEntry&) { return std::error_code{}; }, ec);
  assert(driver && !ec && !driver->Tick(40));
  const std::array<Proposal, 2> changes{{{2, "Steve"}, {2, "filed"}}};
  LogPosition last{};
  assert(driver->SubmitBatch(41, changes, last) == std::errc::value_too_large);
  assert(last.index == 0 && disk.log.size() == 1);

  assert(!driver->SubmitBatch(42, std::span{changes}.first(1), last));
  assert(last.index == INT64_MAX && driver->AppliedIndex() == last.index && disk.log.back().data == "Steve");
}

void StopDuringApply() {
  Disk disk;
  unsigned registered = 0;
  const auto apply = [&](uint64_t index, const LogEntry&) {
    // The second correction fails after the first one took effect. Keep
    // the apply cursor at the last success and leave all entries on disk.
    assert(index <= 3);
    if (index == 3) {
      assert(registered == kChanges.size());
      return std::make_error_code(std::errc::io_error);
    }

    return std::error_code{};
  };

  std::error_code ec;
  auto driver = Driver::Open(Config({"a"}), kTiming, std::make_unique<MemoryStorage>(disk), {}, 0, apply, ec);
  assert(driver && !ec && !driver->Tick(40));
  LogPosition last{};
  assert(driver->SubmitBatch(41, kChanges, last, [&](auto) { ++registered; }) == std::errc::io_error);
  assert(last.index == 4 && disk.log.size() == 4 && driver->AppliedIndex() == 2);
  assert(driver->Tick(42) == std::errc::io_error);
}

void CommitOneAtATime() {
  // A saves all three changes. Limit each packet to one entry so B can
  // acknowledge a shorter prefix. A must wait for each new majority.
  auto options = kTiming;
  options.append_bytes_target = 1;
  Disk front, archive;
  const auto apply = [](uint64_t, const LogEntry&) { return std::error_code{}; };
  std::error_code ec;
  auto leader = Driver::Open(Config(), options, std::make_unique<MemoryStorage>(front), {}, 0, apply, ec);
  assert(leader && !ec);
  auto config = Config();
  config.local_peer = "b";
  auto follower = Driver::Open(config, options, std::make_unique<MemoryStorage>(archive), {}, 0, apply, ec);
  assert(follower && !ec);

  ElectWithFollower(*leader, *follower, 40);
  ReplicateToFollower(*leader, *follower, 40, 40);
  LogPosition last;
  assert(!leader->SubmitBatch(41, kChanges, last));
  assert(last.index == 4 && front.log.size() == 4 && leader->AppliedIndex() == 1);

  TimeMs now = 41;
  for (uint64_t index = 2; index <= last.index; ++index) {
    ReplicateToFollower(*leader, *follower, now, now);
    assert(leader->AppliedIndex() == index && archive.log.size() == index);
    assert(archive.log.back().data == kChanges.at(index - 2).payload);

    now += options.heartbeat_ms;
    assert(!leader->Tick(now));
  }

  ReplicateToFollower(*leader, *follower, now, now);
  assert(follower->AppliedIndex() == last.index);
}

void ReopenAfterFailedSave(std::size_t kept) {
  Disk disk;
  std::vector<std::string> applied;
  const auto apply = [&](uint64_t, const LogEntry& entry) {
    if (entry.kind == EntryKind::kData) {
      applied.push_back(entry.data);
    }

    return std::error_code{};
  };

  std::error_code ec;
  const auto open = [&](TimeMs now) {
    return Driver::Open(Config({"a"}), kTiming, std::make_unique<MemoryStorage>(disk), {}, now, apply, ec);
  };
  auto driver = open(0);
  assert(driver && !ec && !driver->Tick(40));

  // Even a failed sync can leave all the bytes on disk. No local
  // position, packet or application result may escape this driver.
  disk.fail_suffix_after = kept;
  LogPosition last{9, 99};
  bool notified = false;
  assert(driver->SubmitBatch(41, kChanges, last, [&](auto) { notified = true; }) == std::errc::io_error);
  assert(!notified && applied.empty() && last.term == 9 && last.index == 99);
  assert(driver->Tick(42) == std::errc::io_error && driver->TakeRequests().empty());
  driver.reset();

  disk.fail_suffix_after.reset();
  driver = open(43);
  assert(driver && !ec && applied.empty() && !driver->Tick(83));
  assert(applied.size() == kept);
  for (std::size_t i = 0; i < kept; ++i) {
    assert(applied[i] == kChanges[i].payload);
  }

  // A second election at the same desk cannot revive the old queue.
  assert(driver->SubmitBatch(84, kChanges, last) == std::errc::operation_not_permitted);
  assert(!driver->Submit(84, 2, "checked", last));
  assert(last.index == kept + 3 && applied.back() == "checked");
}

}  // namespace
}  // namespace quorumkit::raft::test

int main() {
  using namespace quorumkit::raft::test;
  AdmitTogether();
  LastAvailableIndex();
  StopDuringApply();
  CommitOneAtATime();

  for (std::size_t kept = 0; kept <= kChanges.size(); ++kept) {
    ReopenAfterFailedSave(kept);
  }
}
