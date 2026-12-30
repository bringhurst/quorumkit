#include <algorithm>
#include <atomic>
#include <limits>
#include <utility>

#include "peer_ids.hpp"
#include "replica_state.hpp"
#include "snapshot_index.hpp"

namespace quorumkit::raft::detail {
namespace {

constexpr auto kMaxPosition = static_cast<uint64_t>(std::numeric_limits<int64_t>::max());

std::error_code Invalid() { return std::make_error_code(std::errc::invalid_argument); }

std::optional<uint64_t> NextDownloadId() {
  // Downloads can finish after the driver that admitted them has closed.
  static std::atomic<uint64_t> last{0};
  auto current = last.load(std::memory_order_relaxed);
  while (current != std::numeric_limits<uint64_t>::max()) {
    if (last.compare_exchange_weak(current, current + 1, std::memory_order_relaxed)) {
      return current + 1;
    }
  }

  return std::nullopt;
}

}  // namespace

std::error_code ReplicaState::ReceiveSnapshot(protocol::SnapshotRequest request,
                                              const std::function<std::error_code()>& prepare,
                                              SnapshotAdmission& result) {
  Status before;
  if (auto ec = GetStatus(before)) {
    return ec;
  }

  const auto& [position, voters] = request.snapshot;
  if (request.route.group != options_.group_id || request.route.to != options_.local_peer ||
      request.route.from == options_.local_peer || !ValidId(request.route.from) || !prepare || request.term == 0 ||
      request.term > kMaxPosition || !ValidSnapshotIndex(position.index) || position.term == 0 ||
      position.term > request.term || voters.peers.empty() || !ValidPeers(voters.peers) ||
      !ValidPeers(voters.old_peers)) {
    return Invalid();
  }

  const auto term = request.term;
  if (term < durable_.term) {
    result.reply = {.term = durable_.term, .success = false};
    return {};
  }

  const auto after = replica_.HearLeader(term);
  failed_ = true;
  if (auto ec = Persist(after.hard_state)) {
    return ec;
  }

  failed_ = false;
  heard_leader_term_ = term;
  heard_leader_ = std::move(request.route.from);
  result.contact = true;

  if (before.role == QUORUMKIT_RAFT_LEADER) {
    StopReplication();
  }

  if (position.index <= committed_) {
    result.reply = {.term = durable_.term, .success = true};
    return {};
  }

  const auto download = NextDownloadId();
  if (!download) {
    return std::make_error_code(std::errc::value_too_large);
  }

  if (auto ec = prepare()) {
    return ec;
  }

  result.download_id = download;
  pending_snapshot_ = PendingSnapshot{.id = *download, .term = term, .expected = std::move(request.snapshot)};
  return {};
}

std::error_code ReplicaState::InstallSnapshot(uint64_t id, const StagedInstall* stage,
                                              protocol::SnapshotResponse& response, InstallProgress* progress) {
  Status status;
  if (auto ec = GetStatus(status)) {
    return ec;
  }

  const auto reply = [&](bool success) {
    response = {.term = durable_.term, .success = success};
    return std::error_code{};
  };
  if (!pending_snapshot_ || pending_snapshot_->id != id) {
    return reply(false);
  }

  auto pending = std::move(*pending_snapshot_);
  pending_snapshot_.reset();
  if (pending.term != durable_.term || status.role != QUORUMKIT_RAFT_FOLLOWER) {
    return reply(false);
  }

  const auto position = pending.expected.position;
  const auto index = position.index;
  if (index <= committed_) {
    return reply(true);
  }

  if (!stage) {
    return reply(false);
  }

  if (!stage->verify || !stage->actions.publish || !stage->actions.load) {
    return Invalid();
  }

  if (auto ec = stage->verify(pending.expected)) {
    return ec;
  }

  // A zero term tells the planner to discard the suffix. Only an index
  // past the end of the log can have no term here.
  const auto boundary = storage_->Term(index).value_or(0);
  if (index <= status.last_log.index && boundary == 0) {
    failed_ = true;
    return std::make_error_code(std::errc::illegal_byte_sequence);
  }

  const auto keep = replica_.InstallSnapshot(committed_, position, boundary);
  if (!keep) {
    return Invalid();
  }

  failed_ = true;
  if (auto ec = CommitSnapshotInstall(*storage_, position, *keep, stage->actions, progress)) {
    return ec;
  }

  if (*keep) {
    const auto count = static_cast<std::size_t>(index - options_.snapshot.index);
    terms_.erase(terms_.begin(), terms_.begin() + count);
  } else {
    terms_.clear();
    recovered_through_ = 0;
  }

  options_.snapshot = position;
  options_.snapshot_voters = std::move(pending.expected.voters);
  if (auto ec = RecoverVoters()) {
    return ec;
  }

  committed_ = index;
  failed_ = false;
  return reply(true);
}

// A learner may have a newer configuration waiting in the log. Use the
// voters at the last entry the application has seen.
std::error_code ReplicaState::SnapshotAt(uint64_t applied, SnapshotMetadata& metadata) {
  if (!ValidSnapshotIndex(applied) || applied <= options_.snapshot.index || applied > committed_) {
    return Invalid();
  }

  const auto offset = static_cast<std::size_t>(applied - options_.snapshot.index);
  metadata.position = {.term = terms_.at(offset - 1), .index = applied};
  uint64_t index;
  if (auto ec = ReadVotersThrough(applied, metadata.voters, index)) {
    failed_ = true;
    return ec;
  }

  return metadata.voters.peers.empty() ? Invalid() : std::error_code{};
}

std::error_code ReplicaState::CaptureAt(uint64_t applied, const CaptureSnapshot& capture) {
  Status status;
  if (auto ec = GetStatus(status)) {
    return ec;
  }

  if (!capture) {
    return Invalid();
  }

  SnapshotMetadata metadata;
  if (auto ec = SnapshotAt(applied, metadata)) {
    return ec;
  }

  const auto publication = capture(metadata);
  if (publication.error) {
    failed_ = publication.published;
    return publication.error;
  }

  if (!publication.published) {
    return Invalid();
  }

  failed_ = true;
  if (auto error = storage_->CompactPrefix(applied + 1)) {
    return error;
  }

  const auto offset = static_cast<std::size_t>(applied - options_.snapshot.index);
  terms_.erase(terms_.begin(), terms_.begin() + offset);
  options_.snapshot = metadata.position;
  options_.snapshot_voters = std::move(metadata.voters);
  if (configuration_index_ <= applied) {
    configuration_index_ = applied;
  }

  failed_ = false;
  return {};
}

std::error_code ReplicaState::BuildSnapshot(std::string_view peer, protocol::SnapshotRequest& request, uint64_t& id) {
  Status leader;
  if (auto ec = GetStatus(leader)) {
    return ec;
  }

  if (leader.role != QUORUMKIT_RAFT_LEADER) {
    return std::make_error_code(std::errc::operation_not_permitted);
  }

  const auto remote = progress_.find(peer);
  if (remote == progress_.end() || remote->second.next > options_.snapshot.index) {
    return Invalid();
  }

  auto& progress = remote->second;
  if (progress.snapshot || !progress.appends.empty()) {
    return std::make_error_code(std::errc::operation_in_progress);
  }

  if (replication_id_ == std::numeric_limits<uint64_t>::max()) {
    return std::make_error_code(std::errc::value_too_large);
  }

  request = {.route = {.group = options_.group_id, .from = options_.local_peer, .to = remote->first},
             .term = durable_.term,
             .snapshot = {.position = options_.snapshot, .voters = options_.snapshot_voters}};
  id = ++replication_id_;
  progress.snapshot = {.id = id, .last = options_.snapshot.index};
  progress.replay_base = options_.snapshot.index;
  return {};
}

std::size_t ReplicaState::SnapshotFlights() const {
  // A term change or removal discards the peer's progress. Count the
  // outstanding tickets here so no second counter needs the same resets.
  return std::ranges::count_if(progress_, [](const auto& row) { return row.second.snapshot.has_value(); });
}

bool ReplicaState::ReplayingSnapshot(uint64_t applied) const {
  const auto base = options_.snapshot.index;
  if (!base || replica_.GetStatus().role != QUORUMKIT_RAFT_LEADER) return false;

  // Losing the install reply leaves the peer dependent on the same
  // suffix. A later cut, removal or term change ends this observation.
  return std::ranges::any_of(progress_, [base, applied](const auto& row) {
    return row.second.replay_base == base && row.second.matched < applied;
  });
}

bool ReplicaState::NoteSnapshotOffer(std::string_view peer, uint64_t id) {
  const auto remote = progress_.find(peer);
  if (remote == progress_.end()) return false;
  auto& progress = remote->second;
  if (!progress.snapshot || progress.snapshot->id != id) return false;

  // A new leader or a newly added peer starts a fresh row. Sending the
  // same image to a different learner is its first attempt on that row.
  const bool retry = progress.encoded_base == progress.snapshot->last;
  progress.encoded_base = progress.snapshot->last;
  return retry;
}

bool ReplicaState::HasPendingSnapshot(std::string_view peer, uint64_t id) const {
  const auto remote = progress_.find(peer);
  return remote != progress_.end() && remote->second.snapshot && remote->second.snapshot->id == id;
}

std::error_code ReplicaState::CompleteSnapshot(std::string_view peer, uint64_t id,
                                               const protocol::SnapshotResponse* response, bool* contact) {
  if (contact) {
    *contact = false;
  }

  Status status;
  if (auto ec = GetStatus(status)) {
    return ec;
  }

  if (status.role != QUORUMKIT_RAFT_LEADER || !HasPendingSnapshot(peer, id)) {
    return {};
  }

  auto& progress = progress_.find(peer)->second;
  const auto installed = progress.snapshot->last;
  progress.snapshot.reset();
  if (!response) {
    progress.RecordError();
    return {};
  }

  const auto term = response->term;
  if (term > kMaxPosition) {
    progress.RecordError();
    return Invalid();
  }

  if (term > durable_.term) {
    return ObserveHigherTerm(term);
  }

  if (term < durable_.term) {
    return {};
  }

  if (contact) {
    *contact = true;
  }

  if (response->success) {
    progress.confirmed = true;
    progress.matched = installed;
    if (installed == status.last_log.index) progress.replay_base = 0;
    progress.next = installed + 1;
    progress.probing = false;
    return AdvanceCommit(status);
  }

  return {};
}

}  // namespace quorumkit::raft::detail
