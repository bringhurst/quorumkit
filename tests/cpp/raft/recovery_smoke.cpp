#include <cassert>
#include <cstdint>
#include <optional>
#include <span>
#include <system_error>
#include <vector>

#include "quorumkit/raft/recovery.hpp"
#include "quorumkit/raft/snapshot.hpp"

namespace {

using quorumkit::raft::InstallProgress;
enum class Step { kPublish, kTruncate, kCompact, kLoad };

class RecoveryFixture final : public quorumkit::raft::Storage {
 public:
  uint64_t FirstIndex() const override { return first; }
  uint64_t LastIndex() const override { return first - 1 + terms.size(); }

  std::optional<uint64_t> Term(uint64_t index) const override {
    if (index < first || index > LastIndex() || index == missing) {
      return std::nullopt;
    }

    return terms[index - first];
  }

  std::optional<quorumkit::raft::EntryKind> Kind(uint64_t) const override { return std::nullopt; }
  std::error_code Read(uint64_t, quorumkit::raft::LogEntry&) const override { return Unsupported(); }
  std::error_code Validate(quorumkit::raft::LogEntryView) const override { return Unsupported(); }
  std::error_code SaveTermVote(const quorumkit::raft::TermVote&) override { return Unsupported(); }

  std::error_code LoadTermVote(quorumkit::raft::TermVote& state) const override {
    state = {.term = 3, .voted_for = "voter"};
    return {};
  }

  std::error_code ReplaceSuffix(uint64_t keep_through,
                                std::span<const quorumkit::raft::LogEntryView> entries) override {
    assert(keep_through == first - 1);
    assert(entries.empty());
    if (auto ec = Record(Step::kTruncate)) {
      return ec;
    }

    terms.clear();
    return {};
  }

  std::error_code CompactPrefix(uint64_t first_index) override {
    assert(first <= first_index);
    if (auto ec = Record(Step::kCompact)) {
      return ec;
    }

    if (LastIndex() < first_index) {
      terms.clear();
    } else {
      terms.erase(terms.begin(), terms.begin() + (first_index - first));
    }

    first = first_index;
    return {};
  }

  std::error_code Record(Step step) {
    steps.push_back(step);
    return step == fail_at ? std::make_error_code(std::errc::io_error) : std::error_code{};
  }

  quorumkit::raft::SnapshotActions Actions() {
    return {.publish = [this] { return Record(Step::kPublish); }, .load = [this] { return Record(Step::kLoad); }};
  }

  uint64_t first = 1;
  uint64_t missing = 0;
  std::vector<uint64_t> terms{1, 2, 3};
  std::vector<Step> steps;
  std::optional<Step> fail_at;

 private:
  static std::error_code Unsupported() { return std::make_error_code(std::errc::operation_not_supported); }
};

void KeepMatchingSuffix() {
  RecoveryFixture storage;
  std::error_code ec;
  const auto recovered = quorumkit::raft::RecoverLog(storage, {.term = 2, .index = 2}, {}, ec);
  assert(recovered && !ec);
  assert(recovered->term_vote.term == 3);
  assert(recovered->term_vote.voted_for == "voter");
  assert(recovered->last_log.term == 3 && recovered->last_log.index == 3);
  assert(recovered->log_terms == std::vector<uint64_t>{3});
  assert(storage.FirstIndex() == 1 && storage.LastIndex() == 3);
}

void RequirePublishedSnapshotBeforeDiscardingSuffix() {
  RecoveryFixture storage;
  const quorumkit::raft::LogPosition snapshot{.term = 3, .index = 2};
  std::error_code ec;
  assert(!quorumkit::raft::RecoverLog(storage, snapshot, {}, ec));
  assert(ec == std::errc::invalid_argument);
  assert(storage.FirstIndex() == 1 && storage.LastIndex() == 3);

  const auto verify = [&](quorumkit::raft::LogPosition position) -> std::error_code {
    assert(position.term == snapshot.term && position.index == snapshot.index);
    assert(storage.FirstIndex() == 1 && storage.LastIndex() == 3);
    return {};
  };

  const auto recovered = quorumkit::raft::RecoverLog(storage, snapshot, verify, ec);
  assert(recovered && !ec);
  assert(recovered->log_terms.empty());
  assert(recovered->last_log.term == 3 && recovered->last_log.index == 2);
  assert(storage.FirstIndex() == 3 && storage.LastIndex() == 2);
}

void RequirePublishedSnapshotBeforeAdvancingLogBase() {
  RecoveryFixture storage;
  const quorumkit::raft::LogPosition snapshot{.term = 3, .index = 4};
  std::error_code ec;
  assert(!quorumkit::raft::RecoverLog(storage, snapshot, {}, ec));
  assert(ec == std::errc::invalid_argument);
  assert(storage.FirstIndex() == 1 && storage.LastIndex() == 3);

  const auto unavailable = [](quorumkit::raft::LogPosition) {
    return std::make_error_code(std::errc::no_such_file_or_directory);
  };
  assert(!quorumkit::raft::RecoverLog(storage, snapshot, unavailable, ec));
  assert(ec == std::errc::no_such_file_or_directory);
  assert(storage.FirstIndex() == 1 && storage.LastIndex() == 3);

  const auto verify = [&](quorumkit::raft::LogPosition position) -> std::error_code {
    assert(position.index == snapshot.index && position.term == snapshot.term);
    assert(storage.FirstIndex() == 1 && storage.LastIndex() == 3);
    return {};
  };
  const auto recovered = quorumkit::raft::RecoverLog(storage, snapshot, verify, ec);
  assert(recovered && !ec);
  assert(recovered->last_log.term == 3 && recovered->last_log.index == 4);
  assert(storage.FirstIndex() == 5 && storage.LastIndex() == 4);
}

void RejectMissingTermAtSnapshotBoundary() {
  RecoveryFixture storage;
  storage.missing = 2;
  std::error_code ec;
  assert(!quorumkit::raft::RecoverLog(storage, {.term = 2, .index = 2}, {}, ec));
  assert(ec == std::errc::illegal_byte_sequence);
  assert(storage.FirstIndex() == 1 && storage.LastIndex() == 3);
}

void RejectUnavailableTerm() {
  RecoveryFixture storage;
  storage.terms = {1, 4, 3};
  std::error_code ec;
  assert(!quorumkit::raft::RecoverLog(storage, {}, {}, ec));
  assert(ec == std::errc::illegal_byte_sequence);
  assert(storage.FirstIndex() == 1 && storage.LastIndex() == 3);
}

void RequireRoomForFirstIndex() {
  RecoveryFixture storage;
  const auto original = storage.terms;
  std::error_code ec;
  const auto verify = [](auto) {
    assert(false);
    return std::error_code{};
  };

  for (const uint64_t index : {uint64_t{0}, uint64_t{INT64_MAX}, uint64_t{INT64_MAX} + 1, uint64_t{UINT64_MAX}}) {
    const quorumkit::raft::LogPosition cut{.term = 2, .index = index};
    assert(!quorumkit::raft::RecoverLog(storage, cut, verify, ec) && ec == std::errc::invalid_argument);
    for (bool keep : {false, true}) {
      assert(quorumkit::raft::CommitSnapshotInstall(storage, cut, keep, storage.Actions()) ==
             std::errc::invalid_argument);
    }
    assert(storage.steps.empty() && storage.first == 1 && storage.terms == original);
  }

  // An empty suffix still records the next index on disk.
  const quorumkit::raft::LogPosition last{.term = 2, .index = INT64_MAX - 1};
  assert(!quorumkit::raft::CommitSnapshotInstall(storage, last, false, storage.Actions()));
  assert(storage.first == INT64_MAX && storage.terms.empty());
  const auto recovered = quorumkit::raft::RecoverLog(storage, last, verify, ec);
  assert(recovered && !ec && recovered->last_log.index == last.index && recovered->log_terms.empty());
}

void KeepMatchingSuffixOnInstall() {
  RecoveryFixture storage;
  const quorumkit::raft::LogPosition snapshot{.term = 2, .index = 2};
  InstallProgress progress;
  assert(!quorumkit::raft::CommitSnapshotInstall(storage, snapshot, true, storage.Actions(), &progress));
  assert(progress.suffix == InstallProgress::Suffix::kKeep && progress.first_index == 1);
  assert(progress.through == InstallProgress::Step::kLoadReturned && progress.cut.index == 2);
  const std::vector<Step> expected{Step::kPublish, Step::kCompact, Step::kLoad};
  assert(storage.steps == expected);
  assert(storage.FirstIndex() == 3 && storage.LastIndex() == 3);
  assert(storage.Term(3) == 3);
}

void StopSnapshotInstallAtFirstError() {
  const quorumkit::raft::LogPosition snapshot{.term = 3, .index = 2};
  const std::vector<Step> order{Step::kPublish, Step::kTruncate, Step::kCompact, Step::kLoad};
  // Only the steps before the injected error can appear as finished.
  using Done = InstallProgress::Step;
  const std::vector<Done> before{Done::kNone, Done::kPublished, Done::kTruncated, Done::kCompacted};
  InstallProgress progress;
  std::vector<Step> expected;
  for (auto step : order) {
    RecoveryFixture storage;
    storage.fail_at = step;
    expected.push_back(step);

    assert(quorumkit::raft::CommitSnapshotInstall(storage, snapshot, false, storage.Actions(), &progress) ==
           std::errc::io_error);
    assert(storage.steps == expected);
    assert(progress.cut.term == 3 && progress.cut.index == 2 && progress.first_index == 1);
    assert(progress.suffix == InstallProgress::Suffix::kDiscard && progress.through == before.at(expected.size() - 1));
  }

  RecoveryFixture storage;
  assert(!quorumkit::raft::CommitSnapshotInstall(storage, snapshot, false, storage.Actions(), &progress));
  assert(progress.through == Done::kLoadReturned && progress.suffix == InstallProgress::Suffix::kDiscard);
  assert(storage.steps == order);
  assert(storage.FirstIndex() == 3 && storage.LastIndex() == 2);
}

}  // namespace

int main() {
  KeepMatchingSuffix();
  RequirePublishedSnapshotBeforeDiscardingSuffix();
  RequirePublishedSnapshotBeforeAdvancingLogBase();
  RejectMissingTermAtSnapshotBoundary();
  RejectUnavailableTerm();
  RequireRoomForFirstIndex();
  KeepMatchingSuffixOnInstall();
  StopSnapshotInstallAtFirstError();
}
