#include <cassert>
#include <cstdint>
#include <optional>
#include <span>
#include <system_error>
#include <vector>

#include "quorumkit/recovery.hpp"

namespace {

class RecoveryFixture final : public quorumkit::Storage {
 public:
  uint64_t FirstIndex() const override { return first; }
  uint64_t LastIndex() const override { return first - 1 + terms.size(); }

  std::optional<uint64_t> Term(uint64_t index) const override {
    if (index < first || index > LastIndex() || index == missing) {
      return std::nullopt;
    }

    return terms[index - first];
  }

  std::optional<quorumkit::EntryKind> Kind(uint64_t) const override { return std::nullopt; }
  std::error_code Read(uint64_t, quorumkit::LogEntry&) const override { return Unsupported(); }
  std::error_code Validate(quorumkit::LogEntryView) const override { return Unsupported(); }
  std::error_code SaveTermVote(const quorumkit::TermVote&) override { return Unsupported(); }

  std::error_code LoadTermVote(quorumkit::TermVote& state) const override {
    state = {.term = 3, .voted_for = "voter"};
    return {};
  }

  std::error_code ReplaceSuffix(uint64_t keep_through, std::span<const quorumkit::LogEntryView> entries) override {
    assert(keep_through == first - 1);
    assert(entries.empty());
    terms.clear();
    return {};
  }

  std::error_code CompactPrefix(uint64_t first_index) override {
    assert(LastIndex() < first_index);
    terms.clear();
    first = first_index;
    return {};
  }

  uint64_t first = 1;
  uint64_t missing = 0;
  std::vector<uint64_t> terms{1, 2, 3};

 private:
  static std::error_code Unsupported() { return std::make_error_code(std::errc::operation_not_supported); }
};

void KeepMatchingSuffix() {
  RecoveryFixture storage;
  std::error_code ec;
  const auto recovered = quorumkit::RecoverReplica(storage, {.term = 2, .index = 2}, {}, ec);
  assert(recovered && !ec);
  const auto status = recovered->replica.GetStatus();
  assert(status.hard_state.term == 3);
  assert(status.hard_state.has_vote);
  assert(status.hard_state.voted_for == 0);
  assert(recovered->term_vote.voted_for == "voter");
  assert(status.last_log.term == 3 && status.last_log.index == 3);
  assert(recovered->log_terms == std::vector<uint64_t>{3});
  assert(storage.FirstIndex() == 1 && storage.LastIndex() == 3);
}

void RequirePublishedSnapshotBeforeDiscardingSuffix() {
  RecoveryFixture storage;
  const quorumkit::LogPosition snapshot{.term = 3, .index = 2};
  std::error_code ec;
  assert(!quorumkit::RecoverReplica(storage, snapshot, {}, ec));
  assert(ec == std::errc::invalid_argument);
  assert(storage.FirstIndex() == 1 && storage.LastIndex() == 3);

  const auto verify = [&](quorumkit::LogPosition position) -> std::error_code {
    assert(position.term == snapshot.term && position.index == snapshot.index);
    assert(storage.FirstIndex() == 1 && storage.LastIndex() == 3);
    return {};
  };

  const auto recovered = quorumkit::RecoverReplica(storage, snapshot, verify, ec);
  assert(recovered && !ec);
  assert(recovered->log_terms.empty());
  const auto status = recovered->replica.GetStatus();
  assert(status.last_log.term == 3 && status.last_log.index == 2);
  assert(storage.FirstIndex() == 3 && storage.LastIndex() == 2);
}

void RequirePublishedSnapshotBeforeAdvancingLogBase() {
  RecoveryFixture storage;
  const quorumkit::LogPosition snapshot{.term = 3, .index = 4};
  std::error_code ec;
  assert(!quorumkit::RecoverReplica(storage, snapshot, {}, ec));
  assert(ec == std::errc::invalid_argument);
  assert(storage.FirstIndex() == 1 && storage.LastIndex() == 3);

  const auto unavailable = [](quorumkit::LogPosition) {
    return std::make_error_code(std::errc::no_such_file_or_directory);
  };
  assert(!quorumkit::RecoverReplica(storage, snapshot, unavailable, ec));
  assert(ec == std::errc::no_such_file_or_directory);
  assert(storage.FirstIndex() == 1 && storage.LastIndex() == 3);

  const auto verify = [&](quorumkit::LogPosition position) -> std::error_code {
    assert(position.index == snapshot.index && position.term == snapshot.term);
    assert(storage.FirstIndex() == 1 && storage.LastIndex() == 3);
    return {};
  };
  const auto recovered = quorumkit::RecoverReplica(storage, snapshot, verify, ec);
  assert(recovered && !ec);
  const auto status = recovered->replica.GetStatus();
  assert(status.last_log.term == 3 && status.last_log.index == 4);
  assert(storage.FirstIndex() == 5 && storage.LastIndex() == 4);
}

void RejectMissingTermAtSnapshotBoundary() {
  RecoveryFixture storage;
  storage.missing = 2;
  std::error_code ec;
  assert(!quorumkit::RecoverReplica(storage, {.term = 2, .index = 2}, {}, ec));
  assert(ec == std::errc::illegal_byte_sequence);
  assert(storage.FirstIndex() == 1 && storage.LastIndex() == 3);
}

void RejectUnavailableTerm() {
  RecoveryFixture storage;
  storage.terms = {1, 4, 3};
  std::error_code ec;
  assert(!quorumkit::RecoverReplica(storage, {}, {}, ec));
  assert(ec == std::errc::illegal_byte_sequence);
  assert(storage.FirstIndex() == 1 && storage.LastIndex() == 3);
}

}  // namespace

int main() {
  KeepMatchingSuffix();
  RequirePublishedSnapshotBeforeDiscardingSuffix();
  RequirePublishedSnapshotBeforeAdvancingLogBase();
  RejectMissingTermAtSnapshotBoundary();
  RejectUnavailableTerm();
}
