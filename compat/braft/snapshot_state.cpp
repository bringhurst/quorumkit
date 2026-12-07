#include <limits>
#include <utility>

#include "peer_lists.hpp"
#include "quorumkit/braft/follower_receiver.hpp"

namespace quorumkit::braft {
namespace {

constexpr auto kMaxPosition = static_cast<uint64_t>(std::numeric_limits<int64_t>::max());

std::error_code Invalid() { return std::make_error_code(std::errc::invalid_argument); }

}  // namespace

std::error_code FollowerReceiver::ReceiveSnapshot(protocol::SnapshotRequest request,
                                                  const std::function<std::error_code()>& prepare,
                                                  SnapshotAdmission& result) {
  Status before;
  if (auto ec = GetStatus(before)) {
    return ec;
  }

  const auto& [position, voters] = request.snapshot;
  if (request.route.group != options_.group_id || request.route.to != options_.local_peer ||
      request.route.from == options_.local_peer || !detail::ValidId(request.route.from) || !prepare ||
      request.term == 0 || request.term > kMaxPosition || position.index == 0 || position.index >= kMaxPosition ||
      position.term == 0 || position.term > request.term || voters.peers.empty() || !detail::ValidPeers(voters.peers) ||
      !detail::ValidPeers(voters.old_peers)) {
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

  if (before.role == QUORUMKIT_LEADER) {
    progress_.clear();
    catching_up_.reset();
  }

  if (position.index <= committed_) {
    result.reply = {.term = durable_.term, .success = true};
    return {};
  }

  if (snapshot_id_ == std::numeric_limits<uint64_t>::max()) {
    return std::make_error_code(std::errc::value_too_large);
  }

  if (auto ec = prepare()) {
    return ec;
  }

  result.download_id = ++snapshot_id_;
  pending_snapshot_ = PendingSnapshot{.id = snapshot_id_, .term = term, .expected = std::move(request.snapshot)};
  return {};
}

std::error_code FollowerReceiver::InstallSnapshot(uint64_t id, const StagedInstall* stage,
                                                  protocol::SnapshotResponse& response) {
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
  if (pending.term != durable_.term || status.role != QUORUMKIT_FOLLOWER) {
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

  const auto boundary = storage_->Term(index).value_or(0);
  const auto keep = replica_.InstallSnapshot(committed_, position, boundary);
  if (!keep) {
    return Invalid();
  }

  failed_ = true;
  if (auto ec = CommitSnapshotInstall(*storage_, position, *keep, stage->actions)) {
    return ec;
  }

  if (*keep) {
    const auto count = static_cast<std::size_t>(index - options_.snapshot.index);
    terms_.erase(terms_.begin(), terms_.begin() + count);
  } else {
    terms_.clear();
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

std::error_code FollowerReceiver::CaptureAt(uint64_t applied, const CaptureSnapshot& capture) {
  Status status;
  if (auto ec = GetStatus(status)) {
    return ec;
  }

  if (applied <= options_.snapshot.index || applied > committed_ || !capture) {
    return Invalid();
  }

  const auto offset = static_cast<std::size_t>(applied - options_.snapshot.index);
  SnapshotMetadata metadata{.position = {.term = terms_.at(offset - 1), .index = applied}, .voters = {}};
  uint64_t index;
  if (auto ec = ReadVotersThrough(applied, metadata.voters, index)) {
    failed_ = true;
    return ec;
  }

  if (metadata.voters.peers.empty()) {
    return Invalid();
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

  terms_.erase(terms_.begin(), terms_.begin() + offset);
  options_.snapshot = metadata.position;
  options_.snapshot_voters = std::move(metadata.voters);
  if (configuration_index_ <= applied) {
    configuration_index_ = applied;
  }

  failed_ = false;
  return {};
}

std::error_code FollowerReceiver::BuildSnapshot(std::string_view peer, protocol::SnapshotRequest& request,
                                                uint64_t& id) {
  Status leader;
  if (auto ec = GetStatus(leader)) {
    return ec;
  }

  if (leader.role != QUORUMKIT_LEADER) {
    return std::make_error_code(std::errc::operation_not_permitted);
  }

  const auto remote = progress_.find(peer);
  if (remote == progress_.end() || remote->second.next > options_.snapshot.index) {
    return Invalid();
  }

  auto& progress = remote->second;
  if (progress.pending) {
    return std::make_error_code(std::errc::operation_in_progress);
  }

  if (replication_id_ == std::numeric_limits<uint64_t>::max()) {
    return std::make_error_code(std::errc::value_too_large);
  }

  request = {.route = {.group = options_.group_id, .from = options_.local_peer, .to = remote->first},
             .term = durable_.term,
             .snapshot = {.position = options_.snapshot, .voters = options_.snapshot_voters}};
  id = ++replication_id_;
  progress.pending = {.id = id, .last = options_.snapshot.index, .snapshot = true};
  return {};
}

bool FollowerReceiver::HasPendingSnapshot(std::string_view peer, uint64_t id) const {
  const auto remote = progress_.find(peer);
  return remote != progress_.end() && remote->second.pending && remote->second.pending->snapshot &&
         remote->second.pending->id == id;
}

std::error_code FollowerReceiver::CompleteSnapshot(std::string_view peer, uint64_t id,
                                                   const protocol::SnapshotResponse* response, bool* contact) {
  if (contact) {
    *contact = false;
  }

  Status status;
  if (auto ec = GetStatus(status)) {
    return ec;
  }

  if (status.role != QUORUMKIT_LEADER || !HasPendingSnapshot(peer, id)) {
    return {};
  }

  auto& progress = progress_.find(peer)->second;
  const auto installed = progress.pending->last;
  progress.pending.reset();
  if (!response) {
    return {};
  }

  const auto term = response->term;
  if (term > kMaxPosition) {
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
    progress.next = installed + 1;
    return AdvanceCommit(status);
  }

  return {};
}

}  // namespace quorumkit::braft
