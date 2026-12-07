#include "quorumkit/braft/driver.hpp"

#include <algorithm>
#include <limits>
#include <set>
#include <utility>

namespace quorumkit::braft {
namespace {

TimeMs After(TimeMs now, TimeMs delay) { return now + std::min(delay, std::numeric_limits<TimeMs>::max() - now); }

uint64_t PeerSeed(std::string_view peer, uint64_t seed) {
  uint64_t hash = 14695981039346656037ULL ^ seed;
  for (unsigned char byte : peer) {
    hash = (hash ^ byte) * 1099511628211ULL;
  }

  return hash;
}

std::set<std::string> Voters(const VoterConfiguration& configuration) {
  std::set<std::string> peers(configuration.peers.begin(), configuration.peers.end());
  peers.insert(configuration.old_peers.begin(), configuration.old_peers.end());
  return peers;
}

}  // namespace

Driver::Driver(std::unique_ptr<FollowerReceiver> replica, std::string self, DriverOptions options, TimeMs now,
               uint64_t applied, Apply apply)
    : replica_(std::move(replica)),
      self_(std::move(self)),
      options_(std::move(options)),
      apply_(std::move(apply)),
      now_(now),
      election_deadline_(now),
      applied_(applied),
      random_state_(PeerSeed(self_, options_.seed)) {
  ResetElection();
}

std::unique_ptr<Driver> Driver::Open(FollowerOptions options, DriverOptions driver, TimeMs now, Apply apply,
                                     std::error_code& ec) {
  if (!apply || driver.heartbeat_ms == 0 || driver.election_timeout_ms <= driver.heartbeat_ms ||
      driver.max_entries_per_append == 0 || driver.max_bytes_per_append < options.log_options.max_entry_bytes ||
      driver.voter_catchup_timeout_ms == 0) {
    ec = std::make_error_code(std::errc::invalid_argument);
    return {};
  }

  auto self = options.local_peer;
  const auto applied = options.snapshot.index;
  auto replica = FollowerReceiver::Open(std::move(options), ec);
  if (!replica) {
    return {};
  }

  return std::unique_ptr<Driver>(
      new Driver(std::move(replica), std::move(self), std::move(driver), now, applied, std::move(apply)));
}

std::error_code Driver::GetStatus(Status& status) const {
  if (stop_error_) {
    return stop_error_;
  }

  return replica_->GetStatus(status);
}

std::error_code Driver::GetView(ReplicaView& view) const {
  Status status;
  if (auto ec = GetStatus(status)) {
    return ec;
  }

  view = {.status = status,
          .known_leader = replica_->KnownLeader(),
          .voters = replica_->LatestVoters(),
          .configuration_index = replica_->ConfigurationIndex(),
          .committed = replica_->CommitIndex(),
          .applied = applied_,
          .changing_voters = replica_->ChangingVoters(),
          .leader_ready = status.role == QUORUMKIT_LEADER && leader_barrier_ != 0 && applied_ >= leader_barrier_,
          .transferring = TransferInProgress()};
  return {};
}

std::optional<TimeMs> Driver::NextDeadline() const {
  Status status;
  if (GetStatus(status)) {
    return std::nullopt;
  }

  if (status.role != QUORUMKIT_LEADER) {
    return election_deadline_;
  }

  auto deadline = std::min(heartbeat_deadline_, quorum_deadline_);
  if (transfer_) {
    deadline = std::min(deadline, transfer_->deadline);
  }

  return catchup_deadline_ ? std::min(deadline, *catchup_deadline_) : deadline;
}

uint64_t Driver::AppliedIndex() const { return applied_; }

std::vector<OutboundRequest> Driver::TakeRequests() { return std::exchange(outgoing_, {}); }

void Driver::ResetElection() {
  random_state_ += 0x9e3779b97f4a7c15ULL;
  auto sample = random_state_;
  sample = (sample ^ (sample >> 30)) * 0xbf58476d1ce4e5b9ULL;
  sample = (sample ^ (sample >> 27)) * 0x94d049bb133111ebULL;
  sample ^= sample >> 31;
  const auto jitter = sample % (static_cast<uint64_t>(options_.election_jitter_ms) + 1);
  election_deadline_ = After(now_, options_.election_timeout_ms + jitter);
}

std::error_code Driver::BeginEvent(TimeMs now, Status& before) {
  if (now < now_) {
    return std::make_error_code(std::errc::invalid_argument);
  }

  now_ = now;
  if (transfer_ && now >= transfer_->deadline) {
    transfer_.reset();
    std::erase_if(outgoing_, [](const auto& out) { return out.token.method == RpcMethod::kTimeoutNow; });
  }

  if (auto ec = GetStatus(before)) {
    return ec;
  }

  if (catchup_deadline_ && now >= *catchup_deadline_) {
    catchup_deadline_.reset();
    return replica_->CancelVoterCatchup();
  }

  return {};
}

std::error_code Driver::EndEvent(Status before, std::error_code result, bool reset_election) {
  Status after;
  if (auto ec = GetStatus(after)) {
    stop_error_ = result ? result : ec;
    transfer_.reset();
    outgoing_.clear();
    return stop_error_;
  }

  const bool stepped_down = before.role == QUORUMKIT_LEADER && after.role != QUORUMKIT_LEADER;
  if (stepped_down) {
    leader_barrier_ = 0;
    transfer_.reset();
    outgoing_.clear();
    last_contact_.clear();
  }

  if (reset_election || after.hard_state.term != before.hard_state.term || stepped_down) {
    ResetElection();
  }

  if (!replica_->CatchingUpVoters()) {
    catchup_deadline_.reset();
  }

  if (result) {
    return result;
  }

  const bool became_leader = before.role != QUORUMKIT_LEADER && after.role == QUORUMKIT_LEADER;
  if (became_leader) {
    last_contact_.clear();
    quorum_deadline_ = After(now_, options_.election_timeout_ms);
    LogPosition noop;
    if (auto ec = replica_->AppendLocal(EntryType::kNoOp, {}, noop)) {
      stop_error_ = ec;
      outgoing_.clear();
      return ec;
    }

    leader_barrier_ = noop.index;
  }

  if (auto ec = ApplyCommitted()) {
    return ec;
  }

  if (became_leader) {
    return QueueAppends();
  }

  if (transfer_) {
    return QueueTransfer(after.hard_state.term);
  }

  if (after.role == QUORUMKIT_CANDIDATE &&
      (before.role != after.role || before.hard_state.term != after.hard_state.term)) {
    return QueueVotes(false);
  }

  if (after.pre_vote_term != 0 && before.pre_vote_round != after.pre_vote_round) {
    return QueueVotes(true);
  }

  return {};
}

std::error_code Driver::QueueVotes(bool pre_vote) {
  for (const auto& peer : Voters(replica_->LatestVoters())) {
    if (peer == self_) {
      continue;
    }

    VoteCall call;
    const auto ec = pre_vote ? replica_->MakePreVoteRequest(peer, call) : replica_->MakeVoteRequest(peer, call);
    if (ec) {
      return ec;
    }

    outgoing_.push_back({.token = {.peer = peer,
                                   .method = pre_vote ? RpcMethod::kPreVote : RpcMethod::kRequestVote,
                                   .term = call.term,
                                   .round = call.round},
                         .packet = {.body = std::move(call.body), .attachment = {}}});
  }

  return {};
}

std::error_code Driver::QueueAppends() {
  heartbeat_deadline_ = After(now_, options_.heartbeat_ms);
  const auto peers = replica_->ReplicationPeers();
  std::erase_if(last_contact_,
                [&](const auto& contact) { return !std::binary_search(peers.begin(), peers.end(), contact.first); });

  for (const auto& peer : peers) {
    AppendCall call;
    const auto ec =
        replica_->MakeAppendRequest(peer, options_.max_entries_per_append, options_.max_bytes_per_append, call);
    if (ec == std::errc::operation_in_progress) {
      continue;
    }

    if (ec == std::errc::result_out_of_range) {
      if (!options_.start_snapshot_reader) {
        continue;
      }

      SnapshotCall install;
      if (auto error = replica_->MakeSnapshotRequest(peer, options_.start_snapshot_reader, install)) {
        return error;
      }

      outgoing_.push_back({.token = {.peer = peer,
                                     .method = RpcMethod::kInstallSnapshot,
                                     .replication_id = install.id,
                                     .queued_at = now_,
                                     .snapshot_reader = std::move(install.reader)},
                           .packet = std::move(install.packet)});
      continue;
    }

    if (ec) {
      Status status;
      if (replica_->GetStatus(status)) {
        stop_error_ = ec;
        outgoing_.clear();
      }
      return ec;
    }

    outgoing_.push_back(
        {.token = {.peer = peer, .method = RpcMethod::kAppendEntries, .replication_id = call.id, .queued_at = now_},
         .packet = {.body = std::move(call.body), .attachment = std::move(call.attachment)}});
  }

  return {};
}

std::error_code Driver::QueueTransfer(uint64_t term) {
  if (transfer_->sent) {
    return {};
  }

  RpcPacket packet;
  const auto ec = replica_->MakeTimeoutNow(transfer_->peer, packet);
  if (ec == std::errc::resource_unavailable_try_again) {
    return {};
  }

  if (ec) {
    return ec;
  }

  transfer_->sent = true;
  outgoing_.push_back(
      {.token = {.peer = transfer_->peer, .method = RpcMethod::kTimeoutNow, .term = term, .transfer_id = transfer_->id},
       .packet = std::move(packet)});
  return {};
}

std::error_code Driver::CheckQuorum() {
  std::vector<std::string_view> contacts;
  for (const auto& [peer, sent] : last_contact_) {
    if (now_ - sent < options_.election_timeout_ms) {
      contacts.push_back(peer);
    }
  }

  quorum_deadline_ = After(now_, options_.heartbeat_ms);
  return replica_->CheckLeaderQuorum(contacts);
}

std::error_code Driver::ApplyCommitted() {
  while (applied_ < replica_->CommitIndex()) {
    const auto index = applied_ + 1;
    StoredLogRecord record;
    auto ec = replica_->ReadCommitted(static_cast<int64_t>(index), record);
    if (!ec) {
      ec = apply_(index, record);
    }

    if (ec) {
      stop_error_ = ec;
      outgoing_.clear();
      return ec;
    }

    applied_ = index;
  }

  return {};
}

std::error_code Driver::Tick(TimeMs now) {
  Status before;
  if (auto ec = BeginEvent(now, before)) {
    return ec;
  }

  if (before.role == QUORUMKIT_LEADER) {
    if (now >= quorum_deadline_) {
      if (auto ec = EndEvent(before, CheckQuorum())) {
        return ec;
      }

      if (auto ec = GetStatus(before)) {
        return ec;
      }
    }

    return before.role == QUORUMKIT_LEADER && now >= heartbeat_deadline_ ? QueueAppends() : std::error_code{};
  }

  if (now < election_deadline_) {
    return {};
  }

  ResetElection();
  if (!Voters(replica_->LatestVoters()).contains(self_)) {
    return {};
  }

  Status after;
  return EndEvent(before, replica_->BeginPreCampaign(after));
}

std::error_code Driver::Receive(TimeMs now, RpcMethod method, const RpcPacket& request, RpcPacket& response) {
  Status before;
  if (auto ec = BeginEvent(now, before)) {
    return ec;
  }

  RpcPacket reply;
  bool reset_election = false;
  const auto result = HandleFollowerRpc(*replica_, method, request, reply, &reset_election);
  if (auto ec = EndEvent(before, result, reset_election)) {
    return ec;
  }

  response = std::move(reply);
  return {};
}

std::error_code Driver::BeginSnapshotInstall(TimeMs now, const RpcPacket& request,
                                             std::optional<SnapshotDownloadTask>& download, RpcPacket& response) {
  Status before;
  if (auto ec = BeginEvent(now, before)) {
    return ec;
  }

  bool contact = false;
  const auto result = replica_->BeginSnapshotInstall(request, download, response, &contact);
  return EndEvent(before, result, contact);
}

std::error_code Driver::SaveSnapshot(TimeMs now, const StagedSnapshot::Capture& capture) {
  Status before;
  if (auto ec = BeginEvent(now, before)) {
    return ec;
  }

  return EndEvent(before, replica_->SaveSnapshot(applied_, capture));
}

std::error_code Driver::CompleteSnapshotInstall(TimeMs now, uint64_t id, StagedSnapshot* stage,
                                                const FollowerReceiver::LoadSnapshot& load, RpcPacket& response) {
  Status before;
  if (auto ec = BeginEvent(now, before)) {
    return ec;
  }

  const auto old_commit = replica_->CommitIndex();
  const auto result = replica_->CompleteSnapshotInstall(id, stage, load, response);
  if (!result && replica_->CommitIndex() > old_commit) {
    applied_ = replica_->CommitIndex();
  }

  return EndEvent(before, result);
}

std::error_code Driver::Complete(TimeMs now, const RequestToken& token, const std::optional<RpcPacket>& reply) {
  Status before;
  if (auto ec = BeginEvent(now, before)) {
    return ec;
  }

  const bool append = token.method == RpcMethod::kAppendEntries;
  const bool snapshot = token.method == RpcMethod::kInstallSnapshot;
  if ((append || snapshot) && token.queued_at > now) {
    return std::make_error_code(std::errc::invalid_argument);
  }

  if (!snapshot && reply && !reply->attachment.empty()) {
    if (token.method == RpcMethod::kAppendEntries) {
      if (auto ec = replica_->FinishAppend(token.peer, token.replication_id, std::nullopt)) {
        return EndEvent(before, ec);
      }
    }

    return std::make_error_code(std::errc::bad_message);
  }

  std::error_code result;
  Status after;
  switch (token.method) {
    case RpcMethod::kPreVote:
      if (reply) {
        result = replica_->ReceivePreVoteReply(token.peer, token.round, token.term, reply->body, after);
      }
      break;
    case RpcMethod::kRequestVote:
      if (reply) {
        result = replica_->ReceiveVoteReply(token.peer, token.term, reply->body, after);
      }
      break;
    case RpcMethod::kAppendEntries:
    case RpcMethod::kInstallSnapshot: {
      bool contact;
      if (append) {
        result = replica_->FinishAppend(token.peer, token.replication_id,
                                        reply ? std::optional<std::string_view>{reply->body} : std::nullopt, &contact);
      } else {
        result = replica_->FinishSnapshot(token.peer, token.replication_id, reply ? &*reply : nullptr, &contact);
      }

      if (!result && contact) {
        last_contact_[token.peer] = token.queued_at;
      }
      break;
    }
    case RpcMethod::kTimeoutNow:
      if (reply && transfer_ && token.transfer_id == transfer_->id && token.peer == transfer_->peer &&
          token.term == before.hard_state.term && before.role == QUORUMKIT_LEADER) {
        result = replica_->FinishTimeoutNow(*reply);
      }
      break;
    default:
      return std::make_error_code(std::errc::operation_not_supported);
  }

  return EndEvent(before, result);
}

std::error_code Driver::CheckLeader(uint64_t expected_term, Status before) const {
  if (before.role != QUORUMKIT_LEADER || before.hard_state.term != expected_term) {
    return std::make_error_code(std::errc::operation_not_permitted);
  }

  if (transfer_) {
    return std::make_error_code(std::errc::operation_in_progress);
  }

  return {};
}

bool Driver::TransferInProgress() const { return !stop_error_ && transfer_.has_value(); }

std::error_code Driver::TransferLeadership(TimeMs now, uint64_t expected_term, std::optional<std::string> peer) {
  Status before;
  if (auto ec = BeginEvent(now, before)) {
    return ec;
  }

  if (auto ec = CheckLeader(expected_term, before)) {
    return ec;
  }

  if (peer == self_) {
    return {};
  }

  if (!peer) {
    if (replica_->ChangingVoters()) {
      return std::make_error_code(std::errc::operation_in_progress);
    }

    peer = replica_->PreferredTransferTarget();
    if (!peer) {
      return std::make_error_code(std::errc::host_unreachable);
    }
  }

  if (transfer_id_ == std::numeric_limits<uint64_t>::max()) {
    return std::make_error_code(std::errc::value_too_large);
  }

  transfer_ =
      Transfer{.peer = std::move(*peer), .id = ++transfer_id_, .deadline = After(now_, options_.election_timeout_ms)};
  if (auto ec = QueueTransfer(expected_term)) {
    transfer_.reset();
    return ec;
  }

  return {};
}

std::error_code Driver::Submit(TimeMs now, uint64_t expected_term, std::string_view payload, LogPosition& position,
                               const Appended& appended) {
  Status before;
  if (auto ec = BeginEvent(now, before)) {
    return ec;
  }

  if (auto ec = CheckLeader(expected_term, before)) {
    return ec;
  }

  const auto ec = replica_->AppendLocal(EntryType::kData, payload, position);
  if (!ec && appended) {
    appended(position);
  }

  if (auto result = EndEvent(before, ec)) {
    return result;
  }

  return QueueAppends();
}

std::error_code Driver::ChangeVoters(TimeMs now, uint64_t expected_term, std::vector<std::string> peers) {
  Status before;
  if (auto ec = BeginEvent(now, before)) {
    return ec;
  }

  if (auto ec = CheckLeader(expected_term, before)) {
    return ec;
  }

  if (auto ec = EndEvent(before, replica_->ChangeVoters(std::move(peers)))) {
    return ec;
  }

  if (replica_->CatchingUpVoters()) {
    catchup_deadline_ = After(now_, options_.voter_catchup_timeout_ms);
  }

  return QueueAppends();
}

std::error_code Driver::CancelVoterCatchup(TimeMs now, uint64_t expected_term) {
  Status before;
  if (auto ec = BeginEvent(now, before)) {
    return ec;
  }

  if (auto ec = CheckLeader(expected_term, before)) {
    return ec;
  }

  return EndEvent(before, replica_->CancelVoterCatchup());
}

}  // namespace quorumkit::braft
