#include <algorithm>
#include <limits>
#include <utility>

#include "peer_ids.hpp"
#include "replica_state.hpp"

namespace quorumkit::raft::detail {
namespace {

constexpr auto kMaxIndex = static_cast<uint64_t>(std::numeric_limits<int64_t>::max());
constexpr auto kMaxTerm = static_cast<uint64_t>(std::numeric_limits<int64_t>::max());

std::error_code NotLeader() { return std::make_error_code(std::errc::operation_not_permitted); }

std::error_code CorruptLog() { return std::make_error_code(std::errc::state_not_recoverable); }

bool Contains(std::span<const std::string> peers, std::string_view peer) {
  return std::find(peers.begin(), peers.end(), peer) != peers.end();
}

// A follower that compacted the previous entry reports its snapshot position.
// Check that both logs can name that position before probing there.
std::optional<uint64_t> SnapshotProbe(const protocol::AppendResponse& response, uint64_t previous, LogPosition snapshot,
                                      std::span<const uint64_t> terms) {
  const auto& hint = response.conflict_start;
  if (!hint || hint->index <= previous || hint->index > response.last_index.value_or(0) ||
      hint->index < snapshot.index) {
    return {};
  }

  const auto offset = hint->index - snapshot.index;
  if (offset > terms.size()) {
    return {};
  }

  const auto term = offset == 0 ? snapshot.term : terms[offset - 1];
  if (term != hint->term) {
    return {};
  }

  return hint->index + 1;
}

uint64_t ConflictNext(const protocol::AppendResponse& response, uint64_t previous, LogPosition snapshot,
                      std::span<const uint64_t> terms) {
  const auto& conflict = response.conflict_start;
  if (!conflict || conflict->term == 0 || conflict->term > response.term || conflict->index == 0 ||
      conflict->index > previous || response.last_index.value_or(previous) < previous) {
    return 0;
  }

  // Search only the prefix before the rejected position. The term table
  // can grow or be compacted while an append is in flight.
  if (previous > snapshot.index) {
    const auto prefix = terms.first(static_cast<std::size_t>(previous - snapshot.index - 1));
    const auto end = std::ranges::upper_bound(prefix, conflict->term);
    if (end != prefix.begin() && end[-1] == conflict->term) {
      return snapshot.index + static_cast<uint64_t>(end - prefix.begin()) + 1;
    }

    if (snapshot.term == conflict->term) {
      return snapshot.index + 1;
    }
  }

  return conflict->index;
}

}  // namespace

void ReplicaState::Progress::RecordError() {
  if (consecutive_errors < std::numeric_limits<int>::max()) {
    ++consecutive_errors;
  }
}

void ReplicaState::StartReplication(Status leader) {
  StopReplication();
  AddReplicationPeers(voters_.peers, leader.last_log.index + 1);
  AddReplicationPeers(voters_.old_peers, leader.last_log.index + 1);
}

void ReplicaState::StopReplication() {
  progress_.clear();
  catching_up_.reset();
}

void ReplicaState::AddReplicationPeers(std::span<const std::string> peers, uint64_t next) {
  for (const auto& peer : peers) {
    if (peer != options_.local_peer) {
      progress_.try_emplace(peer, Progress{.peer_number = PeerNumber(peer), .next = next});
    }
  }
}

void ReplicaState::PruneReplicationPeers() {
  std::erase_if(progress_, [this](const auto& row) {
    return !Contains(voters_.peers, row.first) && !Contains(voters_.old_peers, row.first);
  });
}

std::vector<std::string> ReplicaState::ReplicationPeers() const {
  if (failed_ || replica_.GetStatus().role != QUORUMKIT_RAFT_LEADER) {
    return {};
  }

  std::vector<std::string> peers;
  peers.reserve(progress_.size());
  for (const auto& [peer, _] : progress_) {
    peers.push_back(peer);
  }

  return peers;
}

std::vector<PeerReplication> ReplicaState::ReplicationView() const {
  std::vector<PeerReplication> peers;
  peers.reserve(progress_.size());
  for (const auto& [peer, progress] : progress_) {
    uint64_t entries = 0;
    for (const auto& append : progress.appends) {
      entries += append.last - append.previous;
    }

    peers.push_back({.peer = peer,
                     .next_index = progress.next,
                     .append_entries = entries,
                     .installing_snapshot = progress.snapshot.has_value(),
                     .read_only_from = progress.read_only_from,
                     .consecutive_errors = progress.consecutive_errors,
                     .last_append_send_ms = progress.last_append_send_ms});
  }

  return peers;
}

bool ReplicaState::ReadOnly(Status status) const {
  if (local_read_only_ || status.role != QUORUMKIT_RAFT_LEADER) {
    return local_read_only_;
  }

  const auto writable_majority = [this](const auto& peers) {
    const auto writable = std::ranges::count_if(peers, [this](const auto& peer) {
      const auto remote = progress_.find(peer);
      return remote == progress_.end() || !remote->second.read_only_from;
    });
    return static_cast<std::size_t>(writable) > peers.size() / 2;
  };

  return !writable_majority(voters_.peers) || (!voters_.old_peers.empty() && !writable_majority(voters_.old_peers));
}

uint64_t ReplicaState::ConfigurationIndex() const { return configuration_index_; }

std::optional<std::string> ReplicaState::PreferredTransferTarget() const {
  Status status;
  if (GetStatus(status) || status.role != QUORUMKIT_RAFT_LEADER || ChangingVoters()) {
    return {};
  }

  uint64_t highest = 0;
  std::optional<std::string> target;
  for (const auto& [peer, progress] : progress_) {
    if (progress.confirmed && (!target || progress.matched > highest)) {
      highest = progress.matched;
      target = peer;
    }
  }

  return target;
}

std::error_code ReplicaState::BuildTransfer(std::string_view peer, protocol::TransferRequest& request) const {
  Status status;
  if (auto ec = GetStatus(status)) {
    return ec;
  }

  if (status.role != QUORUMKIT_RAFT_LEADER) {
    return NotLeader();
  }

  if (ChangingVoters()) {
    return std::make_error_code(std::errc::operation_in_progress);
  }

  const auto remote = progress_.find(peer);
  if (remote == progress_.end()) {
    return std::make_error_code(std::errc::invalid_argument);
  }

  // Ongaro's thesis, §3.10. Ask the successor to campaign after it catches up.
  if (!remote->second.confirmed || remote->second.matched < status.last_log.index) {
    return std::make_error_code(std::errc::resource_unavailable_try_again);
  }

  request = {.route = {.group = options_.group_id, .from = options_.local_peer, .to = remote->first},
             .term = durable_.term,
             .old_leader_stepped_down = false};
  return {};
}

std::error_code ReplicaState::CompleteTransfer(const protocol::TransferResponse& response) {
  Status status;
  if (auto ec = GetStatus(status)) {
    return ec;
  }

  if (response.term > kMaxTerm) {
    return std::make_error_code(std::errc::invalid_argument);
  }

  // An accepted transfer starts an election. Watch for a higher term to step down.
  if (response.term > durable_.term) {
    return ObserveHigherTerm(response.term);
  }

  return {};
}

bool ReplicaState::AppendLimits::TakePayload(LogEntryView entry) {
  if (entry.data.size() > bytes || entry.voters.size() > voters ||
      entry.old_voters.size() > voters - entry.voters.size()) {
    return false;
  }

  auto remaining = bytes - entry.data.size();
  for (const auto peers : {entry.voters, entry.old_voters}) {
    for (const auto& peer : peers) {
      if (peer.size() > remaining) {
        return false;
      }

      remaining -= peer.size();
    }
  }

  bytes = remaining;
  voters -= entry.voters.size() + entry.old_voters.size();
  return true;
}

// Stock braft edits the current voters. Ask for a stable list at the
// latest index on disk. Lean returns busy if a change is underway.
MembershipView ReplicaState::LocalChangeGuard() const {
  MembershipView expected;
  expected.group = options_.group_id;
  expected.term = durable_.term;
  expected.configuration_index = configuration_index_;
  expected.voters.peers = voters_.peers;
  return expected;
}

std::error_code ReplicaState::CheckChange(const MembershipView& expected, bool transferring) const {
  if (expected.group != options_.group_id || expected.target || !expected.voters.old_peers.empty()) {
    return std::make_error_code(std::errc::operation_not_permitted);
  }

  // Use the same peer numbers as the election and each later joint entry.
  // A stale plan must never add names to the driver's table.
  std::vector<uint64_t> voters;
  voters.reserve(expected.voters.peers.size());
  for (const auto& peer : expected.voters.peers) {
    const auto it = std::ranges::find(peer_ids_, peer);
    if (it == peer_ids_.end()) {
      return std::make_error_code(std::errc::operation_not_permitted);
    }

    voters.push_back(it - peer_ids_.begin());
  }

  const auto result = replica_.CheckChange(committed_, configuration_index_, transferring || CatchingUpVoters(),
                                           expected.term, expected.configuration_index, voters);
  if (result == QUORUMKIT_RAFT_CHANGE_BUSY) {
    return std::make_error_code(std::errc::operation_in_progress);
  }

  if (result != QUORUMKIT_RAFT_CHANGE_READY) {
    return std::make_error_code(std::errc::operation_not_permitted);
  }

  return {};
}

std::error_code ReplicaState::ChangeVoters(const MembershipView& expected, bool transferring,
                                           std::vector<std::string> peers, std::size_t max_bytes,
                                           std::size_t max_voters) {
  Status leader;
  if (auto ec = GetStatus(leader)) {
    return ec;
  }

  if (auto ec = CheckChange(expected, transferring)) {
    return ec;
  }

  if (peers.empty() || !ValidPeers(peers)) {
    return std::make_error_code(std::errc::invalid_argument);
  }

  if (std::is_permutation(peers.begin(), peers.end(), voters_.peers.begin(), voters_.peers.end())) {
    return {};
  }

  if (leader.last_log.index > kMaxIndex - 2) {
    return std::make_error_code(std::errc::value_too_large);
  }

  const auto validate = [&](LogEntryView entry) {
    AppendLimits limits{.entries = 1, .bytes = max_bytes, .voters = max_voters};
    if (!limits.TakePayload(entry)) {
      return std::make_error_code(std::errc::message_size);
    }

    return storage_->Validate(entry);
  };
  LogEntryView entry{
      .term = leader.hard_state.term, .kind = EntryKind::kConfiguration, .voters = peers, .old_voters = voters_.peers};
  if (auto ec = validate(entry)) {
    return ec;
  }

  entry.old_voters = {};
  if (auto ec = validate(entry)) {
    return ec;
  }

  // The owner runs the check and reservation in one event. StopReplication
  // drops this target on stepdown. A joint entry takes over once written.
  AddReplicationPeers(peers, leader.last_log.index + 1);
  catching_up_ = std::move(peers);
  return AdvanceCommit(leader);
}

uint64_t ReplicaState::LearnerBarrier(uint64_t tip) const {
  return std::max(options_.snapshot.index, tip - std::min<uint64_t>(tip, options_.voter_catchup_margin));
}

std::vector<std::string_view> ReplicaState::LaggingLearners(uint64_t tip) const {
  const auto barrier = LearnerBarrier(tip);
  std::vector<std::string_view> peers;
  if (catching_up_) {
    for (const auto& peer : *catching_up_) {
      if (peer == options_.local_peer || Contains(voters_.peers, peer)) {
        continue;
      }

      const auto& progress = progress_.at(peer);
      if (!progress.confirmed || progress.matched < barrier) {
        peers.push_back(peer);
      }
    }
  }

  return peers;
}

std::error_code ReplicaState::CancelVoterCatchup() {
  Status leader;
  if (auto ec = GetStatus(leader)) {
    return ec;
  }

  if (leader.role != QUORUMKIT_RAFT_LEADER || !catching_up_) {
    return NotLeader();
  }

  catching_up_.reset();
  PruneReplicationPeers();
  return {};
}

std::error_code ReplicaState::CheckCommit(Status leader) {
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

std::error_code ReplicaState::AdvanceCommit(Status leader) {
  for (;;) {
    if (auto ec = CheckCommit(leader)) {
      return ec;
    }

    leader = replica_.MembershipCommitted(committed_);
    if (leader.role != QUORUMKIT_RAFT_LEADER) {
      StopReplication();
      return {};
    }

    if (committed_ != leader.last_log.index) {
      return {};
    }

    if (!voters_.old_peers.empty()) {
      if (auto ec = AppendConfiguration(leader, {})) {
        return ec;
      }
    } else if (catching_up_) {
      std::vector<uint64_t> proposed;
      std::vector<Match> matches;
      proposed.reserve(catching_up_->size());
      matches.reserve(catching_up_->size());
      for (const auto& peer : *catching_up_) {
        const auto id = PeerNumber(peer);
        proposed.push_back(id);

        const auto progress = progress_.find(peer);
        if (progress != progress_.end() && progress->second.confirmed) {
          matches.push_back({.peer = id, .index = progress->second.matched});
        }
      }

      if (!replica_.MembershipCaughtUpThrough(LearnerBarrier(leader.last_log.index), proposed, matches)) {
        return {};
      }

      if (auto ec = AppendConfiguration(leader, proposed)) {
        return ec;
      }

      catching_up_.reset();
    } else {
      PruneReplicationPeers();
      return {};
    }
  }
}

std::error_code ReplicaState::AppendConfiguration(Status& leader, std::span<const uint64_t> new_voters) {
  const bool joint = !new_voters.empty();
  VoterConfiguration voters{.peers = joint ? catching_up_.value() : voters_.peers,
                            .old_peers = joint ? voters_.peers : std::vector<std::string>{}};
  const LogEntryView entry{.term = leader.hard_state.term,
                           .kind = EntryKind::kConfiguration,
                           .voters = voters.peers,
                           .old_voters = voters.old_peers};
  if (auto ec = storage_->Validate(entry)) {
    failed_ = true;
    return ec;
  }

  const auto position = replica_.AppendMembership(committed_, kMaxIndex, new_voters);
  if (!position) {
    failed_ = true;
    return CorruptLog();
  }

  if (auto ec = WriteLocal(leader.last_log.index, {&entry, 1})) {
    return ec;
  }

  leader.last_log = *position;
  voters_ = std::move(voters);
  configuration_index_ = position->index;
  return {};
}

std::error_code ReplicaState::AppendLocal(EntryKind kind, std::string_view payload, LogPosition& position) {
  LogEntryView entry{.term = 0, .kind = kind, .data = payload};
  return AppendLocal({&entry, 1}, position);
}

std::error_code ReplicaState::AppendLocal(std::span<LogEntryView> entries, LogPosition& last) {
  Status status;
  if (auto ec = GetStatus(status)) {
    return ec;
  }

  if (status.role != QUORUMKIT_RAFT_LEADER) {
    return NotLeader();
  }

  if (entries.empty()) {
    return std::make_error_code(std::errc::invalid_argument);
  }

  // Only application writes share a save. The opening barrier, read
  // barriers and membership changes each need their own log entry.
  const auto kind = entries.front().kind;
  if (kind != EntryKind::kData && (entries.size() != 1 || !entries.front().data.empty())) {
    return std::make_error_code(std::errc::invalid_argument);
  }

  if (kind == EntryKind::kData && ReadOnly(status)) {
    return std::make_error_code(std::errc::read_only_file_system);
  }

  // The learner can copy data during this reservation. Only the old
  // voters can commit it. AdvanceCommit checks the new tip again before
  // the joint write (Ongaro's thesis, section 4.2.1).
  const bool pause = catching_up_ && (!options_.write_during_catchup || kind != EntryKind::kData);
  if (pause || (kind == EntryKind::kData && PendingConfiguration())) {
    return std::make_error_code(std::errc::operation_in_progress);
  }

  if (kind == EntryKind::kConfiguration) {
    // The first barrier records the voters that elected us. All changes
    // to those voters go through AppendConfiguration.
    if (configuration_index_ != 0 || !voters_.old_peers.empty()) {
      return std::make_error_code(std::errc::invalid_argument);
    }

    entries.front().voters = voters_.peers;
  }

  // Refuse the entire batch before assigning the first index if even
  // the last entry would fail the store's size or format checks.
  for (auto& entry : entries) {
    if (entry.kind != kind) {
      return std::make_error_code(std::errc::invalid_argument);
    }

    entry.term = status.hard_state.term;
    if (auto ec = storage_->Validate(entry)) {
      return ec;
    }
  }

  // Leave both slots that ChangeVoters checked at admission. Cancellation
  // releases them. Refuse a batch that would spend even the first one.
  const auto limit = catching_up_ ? kMaxIndex - 2 : kMaxIndex;
  const auto previous = status.last_log.index;
  if (previous > limit || entries.size() > limit - previous) {
    return std::make_error_code(std::errc::value_too_large);
  }

  // No other event can change the term or role while Lean assigns
  // consecutive positions. A failed save can leave a prefix on disk.
  // Stop the replica so only recovery can use those entries.
  for (std::size_t i = 0; i < entries.size(); ++i) {
    const auto next = replica_.AppendLocal(limit);
    if (!next) {
      failed_ = true;
      return CorruptLog();
    }

    status.last_log = *next;
  }

  if (auto ec = WriteLocal(previous, entries)) {
    return ec;
  }

  if (kind == EntryKind::kConfiguration) {
    configuration_index_ = status.last_log.index;
  }

  if (auto ec = AdvanceCommit(status)) {
    return ec;
  }

  last = status.last_log;
  return {};
}

std::error_code ReplicaState::WriteLocal(uint64_t previous, std::span<const LogEntryView> entries) {
  failed_ = true;
  if (auto ec = storage_->ReplaceSuffix(previous, entries)) {
    return ec;
  }

  // Every entry was assigned in the same leader term.
  terms_.insert(terms_.end(), entries.size(), entries.front().term);
  failed_ = false;
  return {};
}

std::error_code ReplicaState::BuildAppend(std::string_view peer, AppendLimits limits, AppendBatch& batch,
                                          std::optional<TimeMs> lease_send_time, SharedAppend* shared) {
  Status status;
  if (auto ec = GetStatus(status)) {
    return ec;
  }

  if (status.role != QUORUMKIT_RAFT_LEADER) {
    return NotLeader();
  }

  const auto remote = progress_.find(peer);
  if (remote == progress_.end()) {
    return std::make_error_code(std::errc::invalid_argument);
  }

  auto& progress = remote->second;
  if (progress.snapshot || progress.appends.size() >= limits.flights) {
    return std::make_error_code(std::errc::operation_in_progress);
  }

  auto next = progress.next;
  if (!progress.appends.empty()) {
    const auto& pending = progress.appends.back();
    if (progress.probing || pending.previous == pending.last || next <= options_.snapshot.index) {
      return std::make_error_code(std::errc::operation_in_progress);
    }

    // Speculate only for transmission. The retry position stays where a
    // matching reply left it until another request completes.
    next = std::max(next, pending.last + 1);
    if (next > status.last_log.index) {
      return std::make_error_code(std::errc::operation_in_progress);
    }
  }

  if (next <= options_.snapshot.index) {
    return std::make_error_code(std::errc::result_out_of_range);
  }

  if (replication_id_ == std::numeric_limits<uint64_t>::max()) {
    return std::make_error_code(std::errc::value_too_large);
  }

  if (limits.pending_entries != 0) {
    auto remaining = limits.pending_entries;
    for (const auto& pending : progress.appends) {
      const auto entries = pending.last - pending.previous;
      if (entries >= remaining) {
        return std::make_error_code(std::errc::operation_in_progress);
      }

      remaining -= static_cast<std::size_t>(entries);
    }

    limits.entries = std::min(limits.entries, remaining);
  }

  const auto previous = next - 1;
  const auto offset = static_cast<std::size_t>(previous - options_.snapshot.index);
  const auto term = offset == 0 ? options_.snapshot.term : terms_.at(offset - 1);
  protocol::AppendRequest request{
      .header = {.route = {.group = options_.group_id, .from = options_.local_peer, .to = remote->first},
                 .term = durable_.term,
                 .previous = {.term = term, .index = previous},
                 .leader_commit = committed_},
      .entries = {}};

  // A read-only follower may have to stop in the middle of this batch.
  // Build its request separately. Share only the entries, never the
  // route, request number or the progress recorded for this follower.
  const bool share = shared && !progress.read_only_from;
  if (share && shared->next == next && shared->limit == limits.entries) {
    request.entries = shared->entries;
  } else {
    if (auto ec = ReadBatch(next, status.last_log.index, limits, progress.read_only_from, request.entries)) {
      return ec;
    }

    if (share && shared->entries.empty() && !request.entries.empty()) {
      *shared = {.next = next, .limit = limits.entries, .entries = request.entries};
    }
  }

  if (request.entries.empty() && !progress.appends.empty()) {
    return std::make_error_code(std::errc::operation_in_progress);
  }

  const auto last = previous + request.entries.size();
  PendingAppend pending{.id = ++replication_id_, .previous = previous, .last = last};
  if (lease_send_time && !ChangingVoters() && last >= configuration_index_) {
    pending.lease_contact = LeaseContact{.sent = *lease_send_time, .configuration = configuration_index_};
  }

  progress.appends.push_back(pending);
  batch = {.id = pending.id, .request = std::move(request)};
  return {};
}

// A follower can stop accepting data and still need a voter change.
// Include configuration entries up to the first data entry it must skip.
std::error_code ReplicaState::ReadBatch(uint64_t next, uint64_t last, AppendLimits limits,
                                        std::optional<uint64_t> read_only_from, protocol::EntryBatch& entries) {
  std::vector<LogEntry> records;
  std::size_t data_bytes = 0;
  for (uint64_t index = next; index <= last && records.size() < limits.entries; ++index) {
    LogEntry entry;
    if (auto ec = storage_->Read(index, entry)) {
      failed_ = true;
      return ec;
    }

    if (read_only_from && index >= *read_only_from && entry.kind != EntryKind::kConfiguration) {
      break;
    }

    const LogEntryView view{.term = entry.term,
                            .kind = entry.kind,
                            .data = entry.data,
                            .voters = entry.voters.peers,
                            .old_voters = entry.voters.old_peers};
    if (!limits.TakePayload(view)) {
      if (records.empty()) {
        return std::make_error_code(std::errc::message_size);
      }

      break;
    }

    data_bytes += entry.data.size();
    records.push_back(std::move(entry));
    if (limits.target_bytes != 0 && data_bytes >= limits.target_bytes) {
      break;
    }
  }

  entries = protocol::EntryBatch(std::move(records));
  return {};
}

bool ReplicaState::HasPendingAppend(std::string_view peer, uint64_t call_id) const {
  const auto remote = progress_.find(peer);
  return remote != progress_.end() &&
         std::ranges::find(remote->second.appends, call_id, &PendingAppend::id) != remote->second.appends.end();
}

std::error_code ReplicaState::CompleteAppend(std::string_view peer, uint64_t call_id,
                                             const protocol::AppendResponse* response, bool* contact,
                                             std::optional<TimeMs> send_ms) {
  if (contact) {
    *contact = false;
  }

  Status status;
  if (auto ec = GetStatus(status)) {
    return ec;
  }

  const auto remote = progress_.find(peer);
  if (status.role != QUORUMKIT_RAFT_LEADER || remote == progress_.end()) {
    return {};
  }

  auto& progress = remote->second;
  const auto pending = std::ranges::find(progress.appends, call_id, &PendingAppend::id);
  if (pending == progress.appends.end()) {
    return {};
  }

  const auto sent = *pending;
  progress.appends.erase(pending);
  const auto pause = [&] {
    if (!progress.confirmed || sent.last > progress.matched) {
      progress.probing = true;
    }
  };

  if (!response) {
    progress.RecordError();
    pause();
    return {};
  }

  if (response->term > kMaxIndex || response->last_index.value_or(0) > kMaxIndex) {
    progress.RecordError();
    pause();
    return std::make_error_code(std::errc::invalid_argument);
  }

  progress.consecutive_errors = 0;
  const auto term = response->term;
  if (term > durable_.term) {
    return ObserveHigherTerm(term);
  }

  if (term < durable_.term) {
    pause();
    return {};
  }

  progress.last_append_send_ms = std::max(progress.last_append_send_ms, send_ms);
  if (contact) {
    *contact = true;
  }

  if (response->success) {
    if (sent.last == sent.previous && response->read_only) {
      if (!*response->read_only) {
        progress.read_only_from.reset();
      } else if (!progress.read_only_from) {
        // Keep sending the entries accepted before this heartbeat reply.
        progress.read_only_from = status.last_log.index + 1;
      }
    }

    if (sent.id > progress.last_append_ack) {
      progress.last_append_ack = sent.id;
      if (sent.lease_contact) {
        progress.lease_contact = sent.lease_contact;
      }
    }

    // The follower may have a longer suffix from another leader. This
    // reply confirms only the entries covered by our request.
    progress.confirmed = true;
    progress.probing = false;
    progress.matched = std::max(progress.matched, sent.last);
    progress.next = progress.matched + 1;

    // A later fee starts ordinary replication. It cannot put this peer
    // back into snapshot catch-up until the next offer.
    if (progress.matched == status.last_log.index) progress.replay_base = 0;
    return AdvanceCommit(status);
  }

  // A later batch can succeed before this rejection arrives.
  if (progress.confirmed && sent.last <= progress.matched) {
    return {};
  }

  progress.probing = true;

  // Only a successful retry can advance the match or confirm a read.
  if (auto next = SnapshotProbe(*response, sent.previous, options_.snapshot, terms_)) {
    progress.next = std::max(progress.next, *next);
    return {};
  }

  const auto follower_next = response->last_index ? *response->last_index + 1 : 0;
  const auto conflict_next = ConflictNext(*response, sent.previous, options_.snapshot, terms_);
  const auto next =
      quorumkit_raft_append_retry_index(sent.previous + 1, progress.matched, follower_next, conflict_next);
  if (next == 0) {
    failed_ = true;
    return CorruptLog();
  }

  progress.next = std::min(progress.next, next);
  return {};
}

std::error_code ReplicaState::ObserveHigherTerm(uint64_t term) {
  const auto next = replica_.ObserveTerm(term);
  failed_ = true;
  if (auto ec = Persist(next.hard_state)) {
    return ec;
  }

  StopReplication();
  failed_ = false;
  return {};
}

bool ReplicaState::HasReadQuorum(uint64_t sent_through) const {
  // Open assigns peer number zero to the local replica.
  std::vector<uint64_t> peers{0};
  for (const auto& [_, progress] : progress_) {
    if (progress.last_append_ack > sent_through) {
      peers.push_back(progress.peer_number);
    }
  }

  return replica_.HasLeaderQuorum(peers);
}

bool ReplicaState::HasReadLease(TimeMs now, uint32_t window_ms) const {
  // Open assigns peer number zero to the local replica.
  std::vector<uint64_t> peers{0};
  for (const auto& [_, progress] : progress_) {
    const auto& contact = progress.lease_contact;
    if (contact && contact->configuration == configuration_index_ && contact->sent <= now &&
        now - contact->sent < window_ms) {
      peers.push_back(progress.peer_number);
    }
  }

  return replica_.HasLeaderQuorum(peers);
}

std::error_code ReplicaState::CheckLeaderQuorum(std::span<const std::string_view> contacts) {
  Status status;
  if (auto ec = GetStatus(status)) {
    return ec;
  }

  if (status.role != QUORUMKIT_RAFT_LEADER) {
    return NotLeader();
  }

  std::vector<uint64_t> peers{PeerNumber(options_.local_peer)};
  for (auto peer : contacts) {
    if (progress_.contains(peer)) {
      peers.push_back(PeerNumber(peer));
    }
  }

  const auto after = replica_.CheckLeaderQuorum(peers);
  if (!after) {
    failed_ = true;
    return CorruptLog();
  }

  if (after->role != QUORUMKIT_RAFT_LEADER) {
    StopReplication();
  }

  return {};
}

}  // namespace quorumkit::raft::detail
