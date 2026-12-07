#include <algorithm>
#include <cassert>
#include <utility>

#include "quorumkit/driver.hpp"

namespace {

using namespace quorumkit;

struct Disk {
  TermVote term_vote{};
  uint64_t first = 1;
  std::vector<LogEntry> log;
  bool fail_vote = false;
  bool fail_suffix = false;
};

class MemoryStorage final : public Storage {
 public:
  explicit MemoryStorage(Disk& disk) : disk_(disk) {}

  std::error_code LoadTermVote(TermVote& vote) const override {
    vote = disk_.term_vote;
    return {};
  }

  std::error_code SaveTermVote(const TermVote& vote) override {
    if (disk_.fail_vote) {
      return std::make_error_code(std::errc::io_error);
    }

    disk_.term_vote = vote;
    return {};
  }

  uint64_t FirstIndex() const override { return disk_.first; }
  uint64_t LastIndex() const override { return disk_.first - 1 + disk_.log.size(); }

  std::optional<uint64_t> Term(uint64_t index) const override {
    if (!Has(index)) {
      return std::nullopt;
    }

    return At(index).term;
  }

  std::optional<EntryKind> Kind(uint64_t index) const override {
    if (!Has(index)) {
      return std::nullopt;
    }

    return At(index).kind;
  }

  std::error_code Read(uint64_t index, LogEntry& entry) const override {
    if (!Has(index)) {
      return std::make_error_code(std::errc::result_out_of_range);
    }

    entry = At(index);
    return {};
  }

  std::error_code Validate(LogEntryView) const override { return {}; }

  std::error_code ReplaceSuffix(uint64_t keep, std::span<const LogEntryView> entries) override {
    assert(keep >= FirstIndex() - 1 && keep <= LastIndex());
    if (disk_.fail_suffix) {
      return std::make_error_code(std::errc::io_error);
    }

    disk_.log.resize(keep + 1 - FirstIndex());
    for (const auto& entry : entries) {
      disk_.log.push_back({.term = entry.term,
                           .kind = entry.kind,
                           .data = std::string(entry.data),
                           .voters = {.peers = {entry.voters.begin(), entry.voters.end()},
                                      .old_peers = {entry.old_voters.begin(), entry.old_voters.end()}}});
    }

    return {};
  }

  std::error_code CompactPrefix(uint64_t first) override {
    assert(first >= FirstIndex());
    const auto count = std::min(first - FirstIndex(), LastIndex() - FirstIndex() + 1);
    disk_.log.erase(disk_.log.begin(), disk_.log.begin() + count);
    disk_.first = first;
    return {};
  }

 private:
  bool Has(uint64_t index) const { return index >= FirstIndex() && index <= LastIndex(); }
  const LogEntry& At(uint64_t index) const { return disk_.log.at(index - FirstIndex()); }

  Disk& disk_;
};

constexpr DriverOptions kTiming{.election_timeout_ms = 40, .election_jitter_ms = 0, .heartbeat_ms = 10};

ReplicaConfig Config(std::vector<std::string> peers = {"a", "b"}) {
  return {.group_id = "g", .local_peer = "a", .initial_voters = {.peers = std::move(peers), .old_peers = {}}};
}

void RestoreBeforeTraffic() {
  Disk disk;
  disk.term_vote.term = 4;
  disk.log = {{.term = 3, .kind = EntryKind::kNoOp, .data = {}, .voters = {}},
              {.term = 4, .kind = EntryKind::kData, .data = "committed", .voters = {}},
              {.term = 4, .kind = EntryKind::kData, .data = "uncommitted", .voters = {}}};
  std::vector<int> order;
  Startup startup{.find_snapshot =
                      [&](std::optional<SnapshotMetadata>& snapshot) {
                        order.push_back(1);
                        snapshot =
                            SnapshotMetadata{.position = {.term = 3, .index = 1}, .voters = Config().initial_voters};
                        return std::error_code{};
                      },
                  .prepare =
                      [&] {
                        order.push_back(2);
                        return std::error_code{};
                      },
                  .load_snapshot =
                      [&](const SnapshotMetadata& snapshot) {
                        order.push_back(3);
                        assert(snapshot.position.index == 1 && snapshot.position.term == 3);
                        return std::error_code{};
                      }};
  unsigned applies = 0;
  const auto apply = [&](uint64_t index, const LogEntry& entry) {
    ++applies;
    assert(index == 2 && entry.data == "committed");
    return std::error_code{};
  };
  std::error_code ec;
  auto driver = Driver::Open(Config(), kTiming, std::make_unique<MemoryStorage>(disk), startup, 0, apply, ec);
  assert(driver && !ec && (order == std::vector{1, 2, 3}));
  assert(driver->AppliedIndex() == 1 && applies == 0 && driver->TakeRequests().empty());

  protocol::AppendResponse reply;
  const protocol::AppendHeader append{.route = {.group = "g", .from = "b", .to = "a"},
                                      .term = 4,
                                      .previous = {.term = 4, .index = 3},
                                      .leader_commit = 2};
  assert(!driver->ReceiveAppend(1, append, {}, reply));
  assert(reply.success && reply.last_index == 3 && driver->AppliedIndex() == 2 && applies == 1);

  driver.reset();
  startup.load_snapshot = {};
  order.clear();
  assert(!Driver::Open(Config(), kTiming, std::make_unique<MemoryStorage>(disk), startup, 2, apply, ec));
  assert(ec == std::errc::invalid_argument && order == std::vector{1});
}

void StopOnRequiredWriteFailure() {
  Disk disk;
  auto applied = 0;
  const auto apply = [&](uint64_t index, const LogEntry& entry) {
    assert(index == 1 && entry.data == "x");
    ++applied;
    return std::error_code{};
  };
  std::error_code ec;
  auto driver = Driver::Open(Config(), kTiming, std::make_unique<MemoryStorage>(disk), {}, 0, apply, ec);
  assert(driver && !ec);

  disk.fail_vote = true;
  const protocol::VoteRequest request{.route = {.group = "g", .from = "b", .to = "a"}, .term = 1, .last_log = {}};
  protocol::VoteResponse vote{.term = 99, .granted = true, .previous_term = {}};
  assert(driver->ReceiveVote(1, request, false, vote) == std::errc::io_error);
  assert(vote.term == 99 && disk.term_vote.term == 0 && !disk.term_vote.voted_for);
  assert(driver->Tick(2) == std::errc::io_error && driver->TakeRequests().empty());
  driver.reset();

  disk.fail_vote = false;
  driver = Driver::Open(Config(), kTiming, std::make_unique<MemoryStorage>(disk), {}, 3, apply, ec);
  assert(driver && !ec && !driver->ReceiveVote(4, request, false, vote));
  assert(vote.granted && vote.term == 1 && disk.term_vote.voted_for == "b");

  const protocol::AppendHeader append{.route = request.route, .term = 2, .previous = {}, .leader_commit = 1};
  const LogEntryView entry{.term = 2, .kind = EntryKind::kData, .data = "x"};
  protocol::AppendResponse reply{.term = 99, .success = true, .last_index = {}};
  disk.fail_suffix = true;
  assert(driver->ReceiveAppend(5, append, std::span{&entry, 1}, reply) == std::errc::io_error);
  assert(reply.term == 99 && disk.term_vote.term == 2 && disk.log.empty() && applied == 0);
  assert(driver->Tick(6) == std::errc::io_error && driver->TakeRequests().empty());
  driver.reset();

  disk.fail_suffix = false;
  driver = Driver::Open(Config(), kTiming, std::make_unique<MemoryStorage>(disk), {}, 7, apply, ec);
  assert(driver && !ec && !driver->ReceiveAppend(8, append, std::span{&entry, 1}, reply));
  assert(reply.success && reply.term == 2 && applied == 1 && driver->AppliedIndex() == 1);
}

void AppendedBeforeApplyFailure() {
  Disk disk;
  bool appended = false;
  std::error_code ec;
  auto driver = Driver::Open(
      Config({"a"}), kTiming, std::make_unique<MemoryStorage>(disk), {}, 0,
      [&](uint64_t index, const LogEntry& entry) {
        if (entry.kind == EntryKind::kNoOp) {
          return std::error_code{};
        }

        assert(appended && index == 2 && entry.data == "fail");
        return std::make_error_code(std::errc::io_error);
      },
      ec);
  assert(driver && !ec && !driver->Tick(40));
  ReplicaView view;
  assert(!driver->GetView(view) && view.role == Role::kLeader && view.leader_ready && view.applied == 1);

  LogPosition position;
  const auto result = driver->Submit(41, view.term, "fail", position, [&](LogPosition stored) {
    assert(stored.index == 2 && disk.log.size() == 2 && disk.log.back().data == "fail");
    appended = true;
  });
  assert(result == std::errc::io_error && appended);
  assert(driver->AppliedIndex() == 1 && driver->GetView(view) == result && driver->TakeRequests().empty());
}

}  // namespace

int main() {
  RestoreBeforeTraffic();
  StopOnRequiredWriteFailure();
  AppendedBeforeApplyFailure();
}
