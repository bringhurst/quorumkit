#include "quorumkit/driver.hpp"

#include <algorithm>
#include <limits>
#include <new>
#include <set>
#include <utility>

#include "replica_state.hpp"

namespace quorumkit {
namespace detail {

struct RequestOrigin {};
struct VoteTicket {};

}  // namespace detail
namespace {

TimeMs After(TimeMs now, TimeMs delay) { return now + std::min(delay, std::numeric_limits<TimeMs>::max() - now); }

uint64_t PeerSeed(std::string_view peer, uint64_t seed) {
  uint64_t hash = 14695981039346656037ULL ^ seed;
  for (unsigned char byte : peer) {
    hash = (hash ^ byte) * 1099511628211ULL;
  }

  return hash;
}

bool ValidTiming(uint32_t timeout_ms, uint32_t heartbeat_ms) { return heartbeat_ms != 0 && timeout_ms > heartbeat_ms; }

std::set<std::string> Voters(const VoterConfiguration& configuration) {
  std::set<std::string> peers(configuration.peers.begin(), configuration.peers.end());
  peers.insert(configuration.old_peers.begin(), configuration.old_peers.end());
  return peers;
}

std::vector<LogEntryView> EntryViews(std::span<const LogEntry> entries) {
  std::vector<LogEntryView> views;
  views.reserve(entries.size());
  for (const auto& entry : entries) {
    views.push_back({entry.term, entry.kind, entry.data, entry.voters.peers, entry.voters.old_peers});
  }

  return views;
}

bool WithinAppendLimits(std::span<const LogEntryView> entries, const DriverOptions& options) {
  if (entries.size() > options.max_entries_per_append) {
    return false;
  }

  detail::ReplicaState::AppendLimits limits{.entries = options.max_entries_per_append,
                                            .bytes = options.max_bytes_per_append,
                                            .voters = options.max_voters_per_append};
  for (const auto& entry : entries) {
    if (!limits.TakePayload(entry)) {
      return false;
    }
  }

  return true;
}

std::error_code AppendPending() { return std::make_error_code(std::errc::operation_in_progress); }

}  // namespace

AppendWrite::Completion::Completion(std::shared_ptr<const Ticket> ticket, std::error_code error)
    : ticket_(std::move(ticket)), error_(error) {}

AppendWrite::Completion AppendWrite::Run() && {
  auto run = std::exchange(run_, {});
  if (!run) {
    return {std::exchange(ticket_, {}), std::make_error_code(std::errc::invalid_argument)};
  }

  std::error_code ec;
  try {
    ec = run();
  } catch (const std::bad_alloc&) {
    ec = std::make_error_code(std::errc::not_enough_memory);
  }

  return {std::exchange(ticket_, {}), ec};
}

AppendWrite::Completion AppendWrite::Cancel() && {
  run_ = {};
  return {std::exchange(ticket_, {}), std::make_error_code(std::errc::operation_canceled)};
}

struct Driver::PendingAppend {
  std::shared_ptr<const AppendWrite::Ticket> ticket;
  Status before;
  protocol::AppendHeader header;
  detail::ReplicaState::PreparedAppend plan;
};

Driver::Driver(std::unique_ptr<detail::ReplicaState> replica, std::string self, DriverOptions options, TimeMs now,
               uint64_t applied, Apply apply, FollowingChanged following_changed)
    : replica_(std::move(replica)),
      origin_(std::make_shared<const detail::RequestOrigin>()),
      self_(std::move(self)),
      options_(std::move(options)),
      apply_(std::move(apply)),
      following_changed_(std::move(following_changed)),
      now_(now),
      vote_wait_started_(now),
      election_deadline_(now),
      applied_(applied),
      random_state_(PeerSeed(self_, options_.seed)) {
  ResetElection();
}

Driver::~Driver() = default;

std::unique_ptr<Driver> Driver::Open(ReplicaConfig config, DriverOptions options, std::unique_ptr<Storage> storage,
                                     const Startup& startup, TimeMs now, Apply apply, std::error_code& ec) {
  const bool valid_lease = options.leader_lease_ms == 0 || options.leader_lease_ms < options.voter_holdoff_ms;
  if (!apply || !storage || !ValidTiming(options.election_timeout_ms, options.heartbeat_ms) || !valid_lease ||
      options.max_entries_per_append == 0 || options.max_bytes_per_append == 0 || options.max_voters_per_append == 0 ||
      options.max_append_flights == 0) {
    ec = std::make_error_code(std::errc::invalid_argument);
    return {};
  }

  std::optional<SnapshotMetadata> snapshot;
  if (startup.find_snapshot) {
    ec = startup.find_snapshot(snapshot);
    if (ec) {
      return {};
    }
  }

  if (snapshot && (!startup.load_snapshot || snapshot->position.index == 0)) {
    ec = std::make_error_code(std::errc::invalid_argument);
    return {};
  }

  const auto position = snapshot ? snapshot->position : LogPosition{};
  const auto verified = [&](LogPosition expected) {
    if (snapshot && expected.index == position.index && expected.term == position.term) {
      return std::error_code{};
    }

    return std::make_error_code(std::errc::invalid_argument);
  };
  auto replica =
      detail::ReplicaState::Open({.group_id = std::move(config.group_id),
                                  .local_peer = config.local_peer,
                                  .snapshot = position,
                                  .snapshot_voters = snapshot ? snapshot->voters : std::move(config.initial_voters),
                                  .voter_catchup_margin = options.voter_catchup_margin},
                                 std::move(storage), verified, ec);
  if (!replica) {
    return {};
  }

  if (startup.prepare) {
    ec = startup.prepare();
    if (ec) {
      return {};
    }
  }

  if (snapshot) {
    ec = startup.load_snapshot(*snapshot);
    if (ec) {
      return {};
    }
  }

  return std::unique_ptr<Driver>(new Driver(std::move(replica), std::move(config.local_peer), options, now,
                                            position.index, std::move(apply), startup.following_changed));
}

std::error_code Driver::StoreReady() const { return pending_append_ ? AppendPending() : stop_error_; }

std::error_code Driver::GetStatus(Status& status) const {
  if (auto ec = StoreReady()) {
    return ec;
  }

  return replica_->GetStatus(status);
}

std::error_code Driver::GetView(ReplicaView& view) const {
  Status status;
  if (auto ec = GetStatus(status)) {
    return ec;
  }

  Role role = Role::kFollower;
  if (status.role == QUORUMKIT_LEADER) {
    role = Role::kLeader;
  } else if (status.role == QUORUMKIT_CANDIDATE) {
    role = Role::kCandidate;
  }

  view = {.role = role,
          .term = status.hard_state.term,
          .last_log = status.last_log,
          .known_leader = replica_->KnownLeader(),
          .voters = replica_->LatestVoters(),
          .configuration_index = replica_->ConfigurationIndex(),
          .committed = replica_->CommitIndex(),
          .applied = applied_,
          .snapshot = replica_->SnapshotPosition(),
          .changing_voters = replica_->ChangingVoters(),
          .leader_ready = status.role == QUORUMKIT_LEADER && leader_barrier_ != 0 && applied_ >= leader_barrier_,
          .transferring = TransferInProgress(),
          .read_only = replica_->ReadOnly(status),
          .replication = role == Role::kLeader ? replica_->ReplicationView() : std::vector<PeerReplication>{}};
  return {};
}

std::optional<TimeMs> Driver::NextDeadline() const {
  Status status;
  if (GetStatus(status)) {
    return std::nullopt;
  }

  if (status.role != QUORUMKIT_LEADER) {
    return ElectionDeadline();
  }

  auto deadline = std::min(heartbeat_deadline_, quorum_deadline_.value_or(now_));
  if (transfer_) {
    deadline = std::min(deadline, transfer_->deadline);
  }

  return catchup_deadline_ ? std::min(deadline, *catchup_deadline_) : deadline;
}

uint64_t Driver::AppliedIndex() const { return applied_; }

std::error_code Driver::ReadAppliedData(uint64_t index, std::optional<AppliedData>& entry) const {
  if (auto ec = StoreReady()) {
    return ec;
  }

  if (index == 0) {
    return std::make_error_code(std::errc::invalid_argument);
  }

  if (index <= replica_->SnapshotPosition().index) {
    return std::make_error_code(std::errc::result_out_of_range);
  }

  while (index <= applied_) {
    LogEntry current;
    if (auto ec = replica_->ReadCommitted(index, current)) {
      return ec;
    }

    if (current.kind == EntryKind::kData) {
      entry = AppliedData{.position = {.term = current.term, .index = index}, .data = std::move(current.data)};
      return {};
    }

    if (index == applied_) {
      break;
    }

    ++index;
  }

  entry.reset();
  return {};
}

std::vector<OutboundRequest> Driver::TakeRequests() {
  if (pending_append_) {
    return {};
  }

  auto requests = std::exchange(outgoing_, {});
  for (auto& request : requests) {
    request.token.origin = origin_;
  }

  return requests;
}

void Driver::ResetElection() {
  random_state_ += 0x9e3779b97f4a7c15ULL;
  auto sample = random_state_;
  sample = (sample ^ (sample >> 30)) * 0xbf58476d1ce4e5b9ULL;
  sample = (sample ^ (sample >> 27)) * 0x94d049bb133111ebULL;
  sample ^= sample >> 31;
  const auto jitter = sample % (static_cast<uint64_t>(options_.election_jitter_ms) + 1);
  election_deadline_ = After(now_, options_.election_timeout_ms + jitter);
}

TimeMs Driver::ElectionDeadline() const {
  auto deadline = std::min(election_deadline_, campaign_deadline_.value_or(election_deadline_));
  if (options_.voter_holdoff_ms != 0) {
    deadline = std::max(deadline, After(vote_wait_started_, options_.voter_holdoff_ms));
  }

  return deadline;
}

bool Driver::HoldingVotes() const { return now_ - vote_wait_started_ < options_.voter_holdoff_ms; }

void Driver::ResetVoterCatchup() {
  const auto timeout =
      options_.voter_catchup_timeout_ms == 0 ? options_.election_timeout_ms : options_.voter_catchup_timeout_ms;
  catchup_deadline_ = After(now_, timeout);
}

std::error_code Driver::AdvanceClock(TimeMs now) {
  if (pending_append_) {
    return AppendPending();
  }

  if (now < now_) {
    return std::make_error_code(std::errc::invalid_argument);
  }

  now_ = now;
  return {};
}

std::error_code Driver::BeginEvent(TimeMs now, Status& before) {
  if (auto ec = AdvanceClock(now)) {
    return ec;
  }

  if (transfer_ && now >= transfer_->deadline) {
    transfer_.reset();
    std::erase_if(outgoing_, [](const auto& out) { return out.token.kind == RequestKind::kTransfer; });
  }

  if (auto ec = GetStatus(before)) {
    return ec;
  }

  if (catchup_deadline_ && now >= *catchup_deadline_) {
    if (options_.renew_voter_catchup) {
      const auto lagging = replica_->LaggingLearners(before.last_log.index);
      const auto responsive = [&](std::string_view peer) {
        const auto contact = last_contact_.find(peer);
        return contact != last_contact_.end() && now - contact->second <= options_.election_timeout_ms;
      };

      if (!lagging.empty() && std::ranges::all_of(lagging, responsive)) {
        ResetVoterCatchup();
        return {};
      }
    }

    catchup_deadline_.reset();
    return replica_->CancelVoterCatchup();
  }

  return {};
}

void Driver::ObserveFollowing(const Status& status) {
  if (!following_changed_) {
    return;
  }

  std::optional<Following> current;
  if (status.role == QUORUMKIT_FOLLOWER) {
    if (auto peer = replica_->KnownLeader()) {
      current = Following{.peer = std::move(*peer), .term = status.hard_state.term};
    }
  }

  if (current != following_) {
    following_ = std::move(current);
    following_changed_(following_);
  }
}

std::error_code Driver::EndEvent(Status before, std::error_code result, bool reset_election) {
  Status after;
  if (auto ec = GetStatus(after)) {
    stop_error_ = result ? result : ec;
    transfer_.reset();
    catchup_deadline_.reset();
    outgoing_.clear();
    pending_votes_.clear();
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

  if (stepped_down || !replica_->CatchingUpVoters()) {
    catchup_deadline_.reset();
  }

  if (after.role != QUORUMKIT_FOLLOWER) {
    campaign_deadline_.reset();
  }

  if (after.role != QUORUMKIT_CANDIDATE && after.pre_vote_term == 0) {
    pending_votes_.clear();
  }

  ObserveFollowing(after);
  if (result) {
    return result;
  }

  const bool became_leader = before.role != QUORUMKIT_LEADER && after.role == QUORUMKIT_LEADER;
  if (became_leader) {
    last_contact_.clear();
    LogPosition noop;
    if (auto ec = replica_->AppendLocal(EntryKind::kNoOp, {}, noop)) {
      stop_error_ = ec;
      outgoing_.clear();
      return ec;
    }

    leader_barrier_ = noop.index;
  }

  if (after.role == QUORUMKIT_LEADER) {
    const auto configuration = replica_->ConfigurationIndex();
    const bool entered_joint =
        configuration != quorum_configuration_index_ && !replica_->LatestVoters().old_peers.empty();
    if (entered_joint) {
      // The call's clock sample predates the joint write. Arm the check
      // on the next tick, when the new quorum can answer fresh appends.
      quorum_deadline_.reset();
    } else if (became_leader) {
      quorum_deadline_ = After(now_, options_.election_timeout_ms);
    }

    quorum_configuration_index_ = configuration;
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
  pending_votes_.clear();
  for (const auto& peer : Voters(replica_->LatestVoters())) {
    if (peer == self_) {
      continue;
    }

    protocol::VoteRequest request;
    uint64_t round;
    if (auto ec = replica_->MakeElectionRequest(peer, pre_vote, request, round)) {
      return ec;
    }

    auto ticket = std::make_shared<const detail::VoteTicket>();
    pending_votes_.emplace(peer, ticket);
    outgoing_.push_back({.token = {.peer = peer,
                                   .kind = pre_vote ? RequestKind::kPreVote : RequestKind::kVote,
                                   .term = request.term,
                                   .round = round,
                                   .queued_at = now_,
                                   .vote_ticket = std::move(ticket)},
                         .request = std::move(request)});
  }

  return {};
}

std::error_code Driver::QueueAppends() {
  heartbeat_deadline_ = After(now_, options_.heartbeat_ms);
  const auto peers = replica_->ReplicationPeers();
  std::erase_if(last_contact_,
                [&](const auto& contact) { return !std::binary_search(peers.begin(), peers.end(), contact.first); });

  const auto lease_send_time = options_.leader_lease_ms != 0 ? std::optional{now_} : std::nullopt;
  for (const auto& peer : peers) {
    detail::ReplicaState::AppendBatch batch;
    const auto ec = replica_->BuildAppend(peer,
                                          {.entries = options_.max_entries_per_append,
                                           .bytes = options_.max_bytes_per_append,
                                           .voters = options_.max_voters_per_append,
                                           .target_bytes = options_.append_bytes_target,
                                           .flights = options_.max_append_flights,
                                           .pending_entries = options_.max_pending_append_entries},
                                          batch, lease_send_time);
    if (ec == std::errc::operation_in_progress) {
      continue;
    }

    if (ec == std::errc::result_out_of_range) {
      if (!options_.send_snapshots) {
        continue;
      }

      protocol::SnapshotRequest request;
      uint64_t id;
      if (auto error = replica_->BuildSnapshot(peer, request, id)) {
        return error;
      }

      outgoing_.push_back(
          {.token = {.peer = peer, .kind = RequestKind::kSnapshot, .term = request.term, .id = id, .queued_at = now_},
           .request = std::move(request)});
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

    outgoing_.push_back({.token = {.peer = peer,
                                   .kind = RequestKind::kAppend,
                                   .term = batch.request.header.term,
                                   .id = batch.id,
                                   .queued_at = now_},
                         .request = std::move(batch.request)});
  }

  return {};
}

std::error_code Driver::QueueTransfer(uint64_t term) {
  if (transfer_->sent) {
    return {};
  }

  protocol::TransferRequest request;
  const auto ec = replica_->BuildTransfer(transfer_->peer, request);
  if (ec == std::errc::resource_unavailable_try_again) {
    return {};
  }

  if (ec) {
    return ec;
  }

  transfer_->sent = true;
  outgoing_.push_back({.token = {.peer = transfer_->peer,
                                 .kind = RequestKind::kTransfer,
                                 .term = term,
                                 .id = transfer_->id,
                                 .queued_at = now_},
                       .request = std::move(request)});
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
    LogEntry record;
    auto ec = replica_->ReadCommitted(index, record);
    if (!ec) {
      ec = apply_(index, std::move(record));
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
    if (!quorum_deadline_) {
      quorum_deadline_ = After(now, options_.election_timeout_ms);
      return QueueAppends();
    }

    if (now >= *quorum_deadline_) {
      if (auto ec = EndEvent(before, CheckQuorum())) {
        return ec;
      }

      if (auto ec = GetStatus(before)) {
        return ec;
      }
    }

    return before.role == QUORUMKIT_LEADER && now >= heartbeat_deadline_ ? QueueAppends() : std::error_code{};
  }

  if (now < ElectionDeadline() || HoldingVotes()) {
    return {};
  }

  campaign_deadline_.reset();
  ResetElection();
  if (!Voters(replica_->LatestVoters()).contains(self_)) {
    return {};
  }

  Status after;
  return EndEvent(before, replica_->BeginPreCampaign(after));
}

std::error_code Driver::SetElectionTiming(TimeMs now, uint32_t timeout_ms, uint32_t jitter_ms, uint32_t heartbeat_ms) {
  return UpdateElectionTiming(now, timeout_ms, jitter_ms, heartbeat_ms, false);
}

std::error_code Driver::ScheduleCampaign(TimeMs now, uint32_t timeout_ms, uint32_t jitter_ms, uint32_t heartbeat_ms) {
  return UpdateElectionTiming(now, timeout_ms, jitter_ms, heartbeat_ms, true);
}

std::error_code Driver::UpdateElectionTiming(TimeMs now, uint32_t timeout_ms, uint32_t jitter_ms, uint32_t heartbeat_ms,
                                             bool campaign) {
  if (!ValidTiming(timeout_ms, heartbeat_ms)) {
    return std::make_error_code(std::errc::invalid_argument);
  }

  Status status;
  if (auto ec = BeginEvent(now, status)) {
    return ec;
  }

  if (campaign && status.role != QUORUMKIT_FOLLOWER) {
    return std::make_error_code(std::errc::operation_not_permitted);
  }

  options_.election_timeout_ms = timeout_ms;
  options_.election_jitter_ms = jitter_ms;
  options_.heartbeat_ms = heartbeat_ms;
  if (status.role == QUORUMKIT_LEADER) {
    const auto deadline = After(now, heartbeat_ms);
    heartbeat_deadline_ = std::min(heartbeat_deadline_, deadline);

    if (quorum_deadline_) {
      quorum_deadline_ = std::min(*quorum_deadline_, deadline);
    }
  } else {
    ResetElection();
    if (campaign || campaign_deadline_) {
      campaign_deadline_ = election_deadline_;
    }
  }

  return {};
}

std::error_code Driver::ReceiveVote(TimeMs now, const protocol::VoteRequest& request, bool pre_vote,
                                    protocol::VoteResponse& reply) {
  Status before;
  if (auto ec = BeginEvent(now, before)) {
    return ec;
  }

  protocol::VoteResponse response{};
  const auto result = replica_->Vote(request, response, pre_vote, HoldingVotes());
  if (auto ec = EndEvent(before, result, !pre_vote && response.granted)) {
    return ec;
  }

  reply = response;
  return {};
}

std::error_code Driver::ReceiveAppend(TimeMs now, const protocol::AppendHeader& header,
                                      std::span<const LogEntryView> entries, protocol::AppendResponse& reply) {
  if (!WithinAppendLimits(entries, options_)) {
    return std::make_error_code(std::errc::message_size);
  }

  Status before;
  if (auto ec = BeginEvent(now, before)) {
    return ec;
  }

  protocol::AppendResponse response;
  bool contact = false;
  const auto result = replica_->ReceiveAppend(header, entries, response, contact);
  if (contact) {
    vote_wait_started_ = now;
  }

  if (auto ec = EndEvent(before, result, contact)) {
    return ec;
  }

  reply = response;
  return {};
}

std::error_code Driver::PrepareAppend(TimeMs now, protocol::AppendRequest request, AppendWrite& write) {
  if (write.ticket_) {
    return std::make_error_code(std::errc::invalid_argument);
  }

  // Check the count before allocating a view for each entry.
  if (request.entries.size() > options_.max_entries_per_append) {
    return std::make_error_code(std::errc::message_size);
  }

  std::vector<LogEntryView> views;
  try {
    views = EntryViews(request.entries);
  } catch (const std::bad_alloc&) {
    return std::make_error_code(std::errc::not_enough_memory);
  }

  if (!WithinAppendLimits(views, options_)) {
    return std::make_error_code(std::errc::message_size);
  }

  Status before;
  if (auto ec = BeginEvent(now, before)) {
    return ec;
  }

  std::error_code ec;
  auto plan = replica_->PrepareReceiveAppend(request.header, views, ec);
  if (!plan) {
    return EndEvent(before, ec);
  }

  AppendWrite job;
  job.ticket_ = std::make_shared<const AppendWrite::Ticket>();
  job.run_ = [store = replica_->PinStorage(), writes = plan->writes, entries = std::move(request.entries)] {
    return writes.Run(*store, EntryViews(entries));
  };
  pending_append_ =
      std::make_unique<PendingAppend>(PendingAppend{job.ticket_, before, std::move(request.header), std::move(*plan)});
  write = std::move(job);
  return {};
}

std::error_code Driver::CompleteAppend(TimeMs now, const AppendWrite::Completion& completion,
                                       protocol::AppendResponse& reply) {
  if (!pending_append_ || pending_append_->ticket != completion.ticket_ || now < now_) {
    return std::make_error_code(std::errc::invalid_argument);
  }

  auto pending = std::move(pending_append_);
  now_ = now;
  protocol::AppendResponse response;
  bool contact = false;
  const auto result =
      replica_->FinishReceiveAppend(pending->header, std::move(pending->plan), completion.error_, response, contact);
  if (contact) {
    vote_wait_started_ = now;
  }

  if (auto ec = EndEvent(pending->before, result, contact)) {
    return ec;
  }

  reply = response;
  return {};
}

std::error_code Driver::ReceiveTransfer(TimeMs now, const protocol::TransferRequest& request,
                                        protocol::TransferResponse& reply) {
  Status before;
  if (auto ec = BeginEvent(now, before)) {
    return ec;
  }

  protocol::TransferResponse response;
  if (auto ec = EndEvent(before, replica_->ReceiveTransfer(request, response, HoldingVotes()))) {
    return ec;
  }

  reply = response;
  return {};
}

std::error_code Driver::BeginSnapshotInstall(TimeMs now, protocol::SnapshotRequest request,
                                             const std::function<std::error_code()>& prepare,
                                             SnapshotAdmission& admission) {
  Status before;
  if (auto ec = BeginEvent(now, before)) {
    return ec;
  }

  detail::ReplicaState::SnapshotAdmission result;
  const auto ec = replica_->ReceiveSnapshot(std::move(request), prepare, result);
  if (result.contact) {
    vote_wait_started_ = now;
  }

  if (auto error = EndEvent(before, ec, result.contact)) {
    return error;
  }

  admission = result.download_id ? SnapshotAdmission(*result.download_id) : SnapshotAdmission(result.reply);
  return {};
}

std::error_code Driver::SaveSnapshot(TimeMs now, const CaptureSnapshot& capture) {
  Status before;
  if (auto ec = BeginEvent(now, before)) {
    return ec;
  }

  return EndEvent(before, replica_->CaptureAt(applied_, capture));
}

std::error_code Driver::CompleteSnapshotInstall(TimeMs now, uint64_t id, const StagedInstall* stage,
                                                protocol::SnapshotResponse& reply) {
  Status before;
  if (auto ec = BeginEvent(now, before)) {
    return ec;
  }

  protocol::SnapshotResponse response;
  const auto old_commit = replica_->CommitIndex();
  const auto result = replica_->InstallSnapshot(id, stage, response);
  if (!result && replica_->CommitIndex() > old_commit) {
    applied_ = replica_->CommitIndex();
  }

  if (auto ec = EndEvent(before, result)) {
    return ec;
  }

  reply = response;
  return {};
}

bool Driver::ExpectsReply(const RequestToken& token, TimeMs now, const Status& status) const {
  if (token.origin != origin_) {
    return false;
  }

  switch (token.kind) {
    case RequestKind::kPreVote:
    case RequestKind::kVote: {
      const auto pending = pending_votes_.find(token.peer);
      if (pending == pending_votes_.end() || token.vote_ticket != pending->second) {
        return false;
      }

      if (token.kind == RequestKind::kPreVote) {
        return status.pre_vote_term != 0 && status.pre_vote_term == token.term && status.pre_vote_round == token.round;
      }

      return status.role == QUORUMKIT_CANDIDATE && status.hard_state.term == token.term;
    }
    case RequestKind::kAppend:
      return status.role == QUORUMKIT_LEADER && replica_->HasPendingAppend(token.peer, token.id);
    case RequestKind::kSnapshot:
      return status.role == QUORUMKIT_LEADER && replica_->HasPendingSnapshot(token.peer, token.id);
    case RequestKind::kTransfer:
      return status.role == QUORUMKIT_LEADER && transfer_ && now < transfer_->deadline && token.id == transfer_->id &&
             token.peer == transfer_->peer && token.term == status.hard_state.term;
  }

  return false;
}

std::error_code Driver::Complete(TimeMs now, const RequestToken& token, const Reply* reply) {
  return Complete(now, token, reply, token.queued_at);
}

std::error_code Driver::Complete(TimeMs now, const RequestToken& token, const Reply* reply, TimeMs transport_send_ms) {
  if (token.origin != origin_) {
    return {};
  }

  Status before;
  if (auto ec = BeginEvent(now, before)) {
    return ec;
  }

  if (token.queued_at > now) {
    return std::make_error_code(std::errc::invalid_argument);
  }

  if (!ExpectsReply(token, now, before)) {
    return EndEvent(before, {});
  }

  std::error_code result;
  bool wrong_reply = false;
  switch (token.kind) {
    case RequestKind::kPreVote:
    case RequestKind::kVote:
      pending_votes_.erase(token.peer);
      if (const auto* response = reply ? std::get_if<protocol::VoteResponse>(reply) : nullptr) {
        Status after;
        const auto round = token.kind == RequestKind::kPreVote ? std::optional{token.round} : std::nullopt;
        result = replica_->ReceiveElectionReply(token.peer, round, token.term, *response, after);
      } else {
        wrong_reply = reply != nullptr;
      }
      break;
    case RequestKind::kAppend:
    case RequestKind::kSnapshot: {
      bool contact;
      if (token.kind == RequestKind::kAppend) {
        const auto* response = reply ? std::get_if<protocol::AppendResponse>(reply) : nullptr;
        wrong_reply = reply && !response;
        result = replica_->CompleteAppend(token.peer, token.id, response, &contact, transport_send_ms);
      } else {
        const auto* response = reply ? std::get_if<protocol::SnapshotResponse>(reply) : nullptr;
        wrong_reply = reply && !response;
        result = replica_->CompleteSnapshot(token.peer, token.id, response, &contact);
      }

      if (!result && contact) {
        auto& contact_at = last_contact_[token.peer];
        contact_at = std::max(contact_at, token.queued_at);
      }
      break;
    }
    case RequestKind::kTransfer:
      if (reply) {
        const auto* response = std::get_if<protocol::TransferResponse>(reply);
        wrong_reply = !response;
        if (response) {
          result = replica_->CompleteTransfer(*response);
          if (!result && !response->accepted && response->term == token.term) {
            transfer_.reset();
          }
        }
      }
      break;
  }

  if (wrong_reply && !result) {
    result = std::make_error_code(std::errc::bad_message);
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

  if (options_.voter_holdoff_ms != 0) {
    return std::make_error_code(std::errc::operation_not_supported);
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

std::error_code Driver::SetReadOnly(bool read_only) {
  if (auto ec = StoreReady()) {
    return ec;
  }

  return replica_->SetReadOnly(read_only);
}

std::error_code Driver::Submit(TimeMs now, uint64_t expected_term, std::string_view payload, LogPosition& position,
                               const Appended& appended) {
  return AppendProposal(now, expected_term, EntryKind::kData, payload, position, appended);
}

std::error_code Driver::AppendReadBarrier(TimeMs now, uint64_t expected_term, ReadBarrier& barrier) {
  barrier = {};
  LogPosition position;
  if (auto ec = AppendProposal(now, expected_term, EntryKind::kNoOp, {}, position, {})) {
    return ec;
  }

  barrier.position_ = position;
  barrier.origin_ = origin_;
  return {};
}

std::error_code Driver::CheckReadBarrier(const ReadBarrier& barrier) const {
  Status status;
  if (auto ec = GetStatus(status)) {
    return ec;
  }

  if (barrier.origin_ != origin_) {
    return std::make_error_code(std::errc::operation_not_permitted);
  }

  const auto position = barrier.position_;
  if (auto ec = CheckLeader(position.term, status)) {
    return ec;
  }

  if (position.index == 0 || position.index > status.last_log.index) {
    return std::make_error_code(std::errc::invalid_argument);
  }

  return applied_ >= position.index ? std::error_code{}
                                    : std::make_error_code(std::errc::resource_unavailable_try_again);
}

std::error_code Driver::BeginReadQuorum(TimeMs now, uint64_t expected_term, ReadQuorum& read) {
  Status before;
  if (auto ec = BeginEvent(now, before)) {
    return ec;
  }

  if (auto ec = CheckLeader(expected_term, before)) {
    return ec;
  }

  if (replica_->ChangingVoters()) {
    return std::make_error_code(std::errc::operation_in_progress);
  }

  if (leader_barrier_ == 0 || applied_ < leader_barrier_) {
    return std::make_error_code(std::errc::resource_unavailable_try_again);
  }

  const auto sent_through = replica_->ReplicationSequence();
  if (auto ec = QueueAppends()) {
    return ec;
  }

  read.term_ = expected_term;
  read.configuration_ = replica_->ConfigurationIndex();
  read.commit_ = replica_->CommitIndex();
  read.sent_through_ = sent_through;
  read.origin_ = origin_;
  return {};
}

std::error_code Driver::CheckReadQuorum(const ReadQuorum& read) const {
  if (read.origin_ != origin_) {
    return std::make_error_code(std::errc::operation_not_permitted);
  }

  Status status;
  if (auto ec = GetStatus(status)) {
    return ec;
  }

  if (auto ec = CheckLeader(read.term_, status)) {
    return ec;
  }

  if (read.configuration_ != replica_->ConfigurationIndex() || replica_->ChangingVoters()) {
    return std::make_error_code(std::errc::operation_not_permitted);
  }

  if (applied_ < read.commit_ || !replica_->HasReadQuorum(read.sent_through_)) {
    return std::make_error_code(std::errc::resource_unavailable_try_again);
  }

  return {};
}

std::error_code Driver::CheckReadLease(TimeMs now, uint64_t expected_term) {
  if (options_.leader_lease_ms == 0) {
    return std::make_error_code(std::errc::operation_not_supported);
  }

  if (auto ec = AdvanceClock(now)) {
    return ec;
  }

  Status status;
  if (auto ec = GetStatus(status)) {
    return ec;
  }

  if (auto ec = CheckLeader(expected_term, status)) {
    return ec;
  }

  if (replica_->ChangingVoters()) {
    return std::make_error_code(std::errc::operation_in_progress);
  }

  if (leader_barrier_ == 0 || applied_ < leader_barrier_ || applied_ < replica_->CommitIndex() ||
      !replica_->HasReadLease(now, options_.leader_lease_ms)) {
    return std::make_error_code(std::errc::resource_unavailable_try_again);
  }

  return {};
}

std::error_code Driver::AppendProposal(TimeMs now, uint64_t expected_term, EntryKind kind, std::string_view payload,
                                       LogPosition& position, const Appended& appended) {
  Status before;
  if (auto ec = BeginEvent(now, before)) {
    return ec;
  }

  if (auto ec = CheckLeader(expected_term, before)) {
    return ec;
  }

  if (payload.size() > options_.max_bytes_per_append) {
    return std::make_error_code(std::errc::message_size);
  }

  const auto ec = replica_->AppendLocal(kind, payload, position);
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

  if (auto ec = EndEvent(before, replica_->ChangeVoters(std::move(peers), options_.max_bytes_per_append,
                                                        options_.max_voters_per_append))) {
    return ec;
  }

  if (replica_->CatchingUpVoters()) {
    ResetVoterCatchup();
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

}  // namespace quorumkit
