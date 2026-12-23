#ifndef QUORUMKIT_TESTS_MEMORY_STORAGE_HPP
#define QUORUMKIT_TESTS_MEMORY_STORAGE_HPP

#include <algorithm>
#include <cassert>
#include <functional>

#include "quorumkit/storage.hpp"

namespace quorumkit::test {

struct Disk {
  TermVote term_vote{};
  uint64_t first = 1;
  std::vector<LogEntry> log;
  bool fail_vote = false;
  bool fail_vote_sync = false;
  bool fail_suffix = false;
  bool fail_suffix_sync = false;
  std::optional<std::size_t> fail_suffix_after{};
  std::function<void()> before_replace{};
  std::function<void()> on_close{};
  bool reject_final_configuration = false;
  std::optional<uint64_t> unreadable_term{};
  std::optional<uint64_t> unreadable_kind{};
};

class MemoryStorage final : public Storage {
 public:
  explicit MemoryStorage(Disk& disk) : disk_(disk) {}

  ~MemoryStorage() override {
    if (disk_.on_close) {
      disk_.on_close();
    }
  }

  std::error_code LoadTermVote(TermVote& vote) const override {
    vote = disk_.term_vote;
    return {};
  }

  std::error_code SaveTermVote(const TermVote& vote) override {
    if (disk_.fail_vote) {
      return std::make_error_code(std::errc::io_error);
    }

    disk_.term_vote = vote;
    return disk_.fail_vote_sync ? std::make_error_code(std::errc::io_error) : std::error_code{};
  }

  uint64_t FirstIndex() const override { return disk_.first; }
  uint64_t LastIndex() const override { return disk_.first - 1 + disk_.log.size(); }

  std::optional<uint64_t> Term(uint64_t index) const override {
    if (!Has(index) || disk_.unreadable_term == index) {
      return std::nullopt;
    }

    return At(index).term;
  }

  std::optional<EntryKind> Kind(uint64_t index) const override {
    if (!Has(index) || disk_.unreadable_kind == index) {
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

  std::error_code Validate(LogEntryView entry) const override {
    if (disk_.reject_final_configuration && entry.kind == EntryKind::kConfiguration && entry.old_voters.empty()) {
      return std::make_error_code(std::errc::invalid_argument);
    }

    return {};
  }

  std::error_code ReplaceSuffix(uint64_t keep, std::span<const LogEntryView> entries) override {
    assert(keep >= FirstIndex() - 1 && keep <= LastIndex());
    if (disk_.before_replace) {
      disk_.before_replace();
    }

    if (disk_.fail_suffix) {
      return std::make_error_code(std::errc::io_error);
    }

    disk_.log.resize(keep + 1 - FirstIndex());
    const auto written = std::min(entries.size(), disk_.fail_suffix_after.value_or(entries.size()));
    for (const auto& entry : entries.first(written)) {
      disk_.log.push_back({.term = entry.term,
                           .kind = entry.kind,
                           .data = std::string(entry.data),
                           .voters = {.peers = {entry.voters.begin(), entry.voters.end()},
                                      .old_peers = {entry.old_voters.begin(), entry.old_voters.end()}}});
    }

    const bool failed = disk_.fail_suffix_sync || disk_.fail_suffix_after == written;
    return failed ? std::make_error_code(std::errc::io_error) : std::error_code{};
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

}  // namespace quorumkit::test

#endif
