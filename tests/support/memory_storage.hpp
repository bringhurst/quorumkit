#ifndef QUORUMKIT_TESTS_MEMORY_STORAGE_HPP
#define QUORUMKIT_TESTS_MEMORY_STORAGE_HPP

#include <functional>

#include "volatile_storage.hpp"

namespace quorumkit::raft::test {

struct Disk : detail::MemoryDisk {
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

class MemoryStorage final : public detail::VolatileStorage {
 public:
  explicit MemoryStorage(Disk& disk) : VolatileStorage(disk), disk_(disk) {}

  ~MemoryStorage() override {
    if (disk_.on_close) {
      disk_.on_close();
    }
  }

  std::error_code SaveTermVote(const TermVote& vote) override {
    if (disk_.fail_vote) {
      return std::make_error_code(std::errc::io_error);
    }

    auto result = VolatileStorage::SaveTermVote(vote);
    return disk_.fail_vote_sync ? std::make_error_code(std::errc::io_error) : result;
  }

  std::optional<uint64_t> Term(uint64_t index) const override {
    return disk_.unreadable_term == index ? std::nullopt : VolatileStorage::Term(index);
  }

  std::optional<EntryKind> Kind(uint64_t index) const override {
    return disk_.unreadable_kind == index ? std::nullopt : VolatileStorage::Kind(index);
  }

  std::error_code Validate(LogEntryView entry) const override {
    if (disk_.reject_final_configuration && entry.kind == EntryKind::kConfiguration && entry.old_voters.empty()) {
      return std::make_error_code(std::errc::invalid_argument);
    }

    return {};
  }

  std::error_code ReplaceSuffix(uint64_t keep, std::span<const LogEntryView> entries) override {
    if (disk_.before_replace) {
      disk_.before_replace();
    }

    if (disk_.fail_suffix) {
      return std::make_error_code(std::errc::io_error);
    }

    const auto written = std::min(entries.size(), disk_.fail_suffix_after.value_or(entries.size()));
    auto result = VolatileStorage::ReplaceSuffix(keep, entries.first(written));

    const bool failed = disk_.fail_suffix_sync || disk_.fail_suffix_after == written;
    return failed ? std::make_error_code(std::errc::io_error) : result;
  }

 private:
  Disk& disk_;
};

}  // namespace quorumkit::raft::test

#endif
