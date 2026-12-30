#ifndef QUORUMKIT_RAFT_PROTOCOL_HPP
#define QUORUMKIT_RAFT_PROTOCOL_HPP

#include <cstdint>
#include <initializer_list>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "quorumkit/raft/log_storage.hpp"
#include "quorumkit/raft/types.hpp"

namespace quorumkit::raft::protocol {

// The group and peer IDs name replicas. The transport chooses addresses.
struct Route {
  std::string group;
  std::string from;
  std::string to;
};

struct LeaderDisruption {
  std::string peer;
  uint64_t term;
};

struct VoteRequest {
  Route route;
  uint64_t term;
  LogPosition last_log;
  std::optional<LeaderDisruption> disrupted_leader{};
};

struct VoteResponse {
  uint64_t term;
  bool granted;
  std::optional<uint64_t> previous_term;
  std::optional<bool> disrupted{};
  std::optional<bool> rejected_by_lease{};
};

struct AppendHeader {
  Route route;
  uint64_t term;
  LogPosition previous;
  uint64_t leader_commit;
};

// Followers at the same position can share one array of entries. Each
// request owns a reference, so a slow send can outlive log compaction or
// the driver. Keep a copy of the batch for as long as a view is in use.
class EntryBatch {
 public:
  EntryBatch() = default;
  EntryBatch(std::initializer_list<LogEntry> entries) : EntryBatch(std::vector<LogEntry>(entries)) {}
  EntryBatch(std::vector<LogEntry> entries) {
    // A heartbeat needs no allocation.
    if (!entries.empty()) {
      entries_ = std::make_shared<const std::vector<LogEntry>>(std::move(entries));
    }
  }

  [[nodiscard]] std::span<const LogEntry> View() const {
    return entries_ ? std::span<const LogEntry>(*entries_) : std::span<const LogEntry>{};
  }

  [[nodiscard]] auto begin() const { return View().begin(); }
  [[nodiscard]] auto end() const { return View().end(); }
  [[nodiscard]] bool empty() const { return !entries_; }
  [[nodiscard]] std::size_t size() const { return View().size(); }
  [[nodiscard]] const LogEntry& front() const { return View().front(); }
  [[nodiscard]] const LogEntry& operator[](std::size_t index) const { return View()[index]; }

 private:
  std::shared_ptr<const std::vector<LogEntry>> entries_;
};

struct AppendRequest {
  AppendHeader header;
  EntryBatch entries;
};

struct AppendResponse {
  uint64_t term;
  bool success;
  std::optional<uint64_t> last_index;
  std::optional<bool> read_only{};  // Reported on a successful heartbeat.
  // On rejection, the first available index in the conflicting term.
  // A position past the requested previous index marks the follower's snapshot.
  std::optional<LogPosition> conflict_start{};
};

struct TransferRequest {
  Route route;
  uint64_t term;
  std::optional<bool> old_leader_stepped_down{};
};

struct TransferResponse {
  uint64_t term;
  bool accepted;
};

struct SnapshotRequest {
  Route route;
  uint64_t term;
  SnapshotMetadata snapshot;
};

struct SnapshotResponse {
  uint64_t term;
  bool success;
};

}  // namespace quorumkit::raft::protocol

#endif
