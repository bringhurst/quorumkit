#ifndef QUORUMKIT_RAFT_VOLATILE_STORAGE_HPP
#define QUORUMKIT_RAFT_VOLATILE_STORAGE_HPP

#include <algorithm>
#include <cassert>
#include <vector>

#include "quorumkit/raft/storage.hpp"

namespace quorumkit::raft {

// What survives a simulated crash? Keep one disk per voter. Destroy the
// driver and open another one on the same disk to recover the vote and log.
// A process exit discards all the bytes. Use durable storage on a live host.
struct MemoryDisk {
  TermVote term_vote{};
  uint64_t first = 1;
  std::vector<LogEntry> log;
};

// Give the driver exclusive use of the disk until it closes. Keep the disk
// alive while the driver or an append job can still reach it.
class VolatileStorage : public Storage {
 public:
  explicit VolatileStorage(MemoryDisk& disk) : disk_(disk) {}

  std::error_code LoadTermVote(TermVote& vote) const override {
    vote = disk_.term_vote;
    return {};
  }

  std::error_code SaveTermVote(const TermVote& vote) override {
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

  MemoryDisk& disk_;
};

}  // namespace quorumkit::raft

#endif
