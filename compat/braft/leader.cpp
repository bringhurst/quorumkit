#include <algorithm>
#include <deque>
#include <limits>
#include <utility>

#include "quorumkit/braft/append_entries.hpp"
#include "quorumkit/braft/follower_receiver.hpp"
#include "storage_meta.pb.h"

namespace quorumkit::braft {
namespace {

constexpr auto kMaxIndex = static_cast<uint64_t>(std::numeric_limits<int64_t>::max());
constexpr std::size_t kMaxReplyBytes = 4096;

std::error_code NotLeader() { return std::make_error_code(std::errc::operation_not_permitted); }

std::error_code CorruptLog() { return std::make_error_code(std::errc::state_not_recoverable); }

bool ToAppendEntry(const StoredLogRecord& row, AppendEntry& entry) {
  entry = {.term = row.term, .type = row.type, .data = row.payload, .peers = {}, .old_peers = {}};
  if (row.type != EntryType::kConfiguration) {
    return true;
  }

  compat::wire::ConfigurationMeta configuration;
  if (!configuration.ParseFromString(row.payload)) {
    return false;
  }

  entry.data = {};
  entry.peers.assign(configuration.peers().begin(), configuration.peers().end());
  entry.old_peers.assign(configuration.old_peers().begin(), configuration.old_peers().end());
  return true;
}

}  // namespace

void FollowerReceiver::StartReplication(Status leader) {
  progress_.clear();
  const auto add = [this, next = leader.last_log.index + 1](const std::string& peer) {
    if (peer != options_.local_peer) {
      progress_.try_emplace(peer, Progress{.next = next});
    }
  };

  std::for_each(voters_.peers.begin(), voters_.peers.end(), add);
  std::for_each(voters_.old_peers.begin(), voters_.old_peers.end(), add);
}

std::error_code FollowerReceiver::AdvanceCommit(Status leader) {
  const auto skip = static_cast<std::size_t>(committed_ - options_.snapshot.index);
  const auto term = skip == 0 ? options_.snapshot.term : terms_.at(skip - 1);
  std::vector<Match> matches;
  matches.reserve(progress_.size() + 1);
  matches.push_back({.peer = PeerNumber(options_.local_peer), .index = leader.last_log.index});
  for (const auto& [peer, progress] : progress_) {
    matches.push_back({.peer = PeerNumber(peer), .index = progress.matched});
  }

  const auto next = replica_.LeaderCommit({.term = term, .index = committed_},
                                          std::span<const uint64_t>{terms_}.subspan(skip), matches);
  if (!next) {
    failed_ = true;
    return CorruptLog();
  }

  committed_ = *next;
  return {};
}

std::error_code FollowerReceiver::AppendLocal(EntryType type, std::string_view payload, LogPosition& position) {
  Status status;
  if (auto ec = GetStatus(status)) {
    return ec;
  }

  if (status.role != QUORUMKIT_LEADER) {
    return NotLeader();
  }

  if (type != EntryType::kData && (type != EntryType::kNoOp || !payload.empty())) {
    return std::make_error_code(std::errc::invalid_argument);
  }

  if (payload.size() > options_.log_options.max_entry_bytes || payload.size() > std::numeric_limits<int>::max()) {
    return std::make_error_code(std::errc::message_size);
  }

  const auto next = replica_.AppendLocal(kMaxIndex);
  if (!next) {
    return std::make_error_code(std::errc::value_too_large);
  }

  const LogRecord record{.term = static_cast<int64_t>(next->term), .type = type, .payload = payload};
  failed_ = true;
  if (auto ec = log_->ReplaceSuffix(static_cast<int64_t>(status.last_log.index), std::span{&record, 1})) {
    return ec;
  }

  terms_.push_back(next->term);
  status.last_log = *next;
  if (auto ec = AdvanceCommit(status)) {
    return ec;
  }

  failed_ = false;
  position = *next;
  return {};
}

std::error_code FollowerReceiver::MakeAppendRequest(std::string_view peer, std::size_t max_entries,
                                                    std::size_t max_bytes, AppendCall& call) {
  Status status;
  if (auto ec = GetStatus(status)) {
    return ec;
  }

  if (status.role != QUORUMKIT_LEADER) {
    return NotLeader();
  }

  const auto remote = progress_.find(peer);
  if (remote == progress_.end()) {
    return std::make_error_code(std::errc::invalid_argument);
  }

  auto& progress = remote->second;
  if (progress.pending) {
    return std::make_error_code(std::errc::operation_in_progress);
  }

  if (progress.next <= options_.snapshot.index) {
    return std::make_error_code(std::errc::result_out_of_range);
  }

  if (append_id_ == std::numeric_limits<uint64_t>::max()) {
    return std::make_error_code(std::errc::value_too_large);
  }

  const auto previous = progress.next - 1;
  const auto offset = static_cast<std::size_t>(previous - options_.snapshot.index);
  const auto term = offset == 0 ? options_.snapshot.term : terms_.at(offset - 1);
  AppendEntriesRequest request{.group_id = options_.group_id,
                               .server_id = options_.local_peer,
                               .peer_id = remote->first,
                               .term = durable_.term,
                               .prev_log_term = static_cast<int64_t>(term),
                               .prev_log_index = static_cast<int64_t>(previous),
                               .committed_index = static_cast<int64_t>(committed_),
                               .entries = {}};
  std::deque<StoredLogRecord> rows;
  for (uint64_t index = progress.next; index <= status.last_log.index && rows.size() < max_entries; ++index) {
    StoredLogRecord row;
    if (auto ec = log_->Read(static_cast<int64_t>(index), row)) {
      failed_ = true;
      return ec;
    }

    if (row.payload.size() > max_bytes) {
      if (rows.empty()) {
        return std::make_error_code(std::errc::message_size);
      }

      break;
    }

    max_bytes -= row.payload.size();
    rows.push_back(std::move(row));
    AppendEntry entry;
    if (!ToAppendEntry(rows.back(), entry)) {
      failed_ = true;
      return CorruptLog();
    }

    request.entries.push_back(std::move(entry));
  }

  AppendCall next{.id = append_id_ + 1, .body = {}, .attachment = {}};
  if (auto ec = EncodeAppendEntries(request, next.body, next.attachment)) {
    return ec;
  }

  append_id_ = next.id;
  progress.pending = {.id = next.id, .last = previous + request.entries.size()};
  call = std::move(next);
  return {};
}

std::error_code FollowerReceiver::FinishAppend(std::string_view peer, uint64_t call_id,
                                               std::optional<std::string_view> response) {
  Status status;
  if (auto ec = GetStatus(status)) {
    return ec;
  }

  const auto remote = progress_.find(peer);
  if (status.role != QUORUMKIT_LEADER || remote == progress_.end()) {
    return {};
  }

  auto& progress = remote->second;
  if (!progress.pending || progress.pending->id != call_id) {
    return {};
  }

  const auto sent_last = progress.pending->last;
  progress.pending.reset();
  if (!response) {
    return {};
  }

  AppendEntriesResponse reply;
  if (response->size() > kMaxReplyBytes) {
    return std::make_error_code(std::errc::message_size);
  }

  if (auto ec = DecodeAppendResponse(*response, reply)) {
    return ec;
  }

  if (reply.term > durable_.term) {
    const auto next = replica_.ObserveTerm(static_cast<uint64_t>(reply.term));
    failed_ = true;
    if (auto ec = Persist(next.hard_state)) {
      return ec;
    }

    failed_ = false;
    return {};
  }

  if (reply.term < durable_.term) {
    return {};
  }

  if (reply.success) {
    progress.matched = std::max(progress.matched, sent_last);
    progress.next = progress.matched + 1;
    return AdvanceCommit(status);
  }

  auto next = progress.next - 1;
  if (reply.last_log_index) {
    next = std::min(next, static_cast<uint64_t>(*reply.last_log_index) + 1);
  }

  progress.next = std::max(next, progress.matched + 1);
  return {};
}

}  // namespace quorumkit::braft
