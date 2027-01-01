#include "quorumkit/raft/driver.hpp"

#include <algorithm>
#include <utility>

#include "driver_internal.hpp"

namespace quorumkit::raft {
namespace detail {

struct RequestOrigin {};

}  // namespace detail

namespace {

uint64_t PeerSeed(std::string_view peer, uint64_t seed) {
  uint64_t hash = 14695981039346656037ULL ^ seed;
  for (unsigned char byte : peer) {
    hash = (hash ^ byte) * 1099511628211ULL;
  }

  return hash;
}

std::error_code AppendPending() { return std::make_error_code(std::errc::operation_in_progress); }

}  // namespace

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
  if (!apply || !storage || !detail::ValidTiming(options.election_timeout_ms, options.heartbeat_ms) || !valid_lease ||
      options.max_entries_per_append == 0 || options.max_bytes_per_append == 0 || options.max_voters_per_append == 0 ||
      options.max_append_flights == 0 || options.max_snapshot_flights == 0) {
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
                                  .voter_catchup_margin = options.voter_catchup_margin,
                                  .write_during_catchup = options.write_during_catchup},
                                 std::move(storage), verified, ec);
  if (!replica) {
    return {};
  }

  if (options.record_initial_voters && replica->ConfigurationIndex() == 0) {
    detail::ReplicaState::AppendLimits limits{
        .entries = 1, .bytes = options.max_bytes_per_append, .voters = options.max_voters_per_append};
    const auto& voters = replica->LatestVoters();
    if (!voters.old_peers.empty() ||
        !limits.TakePayload({.term = 0, .kind = EntryKind::kConfiguration, .voters = voters.peers})) {
      ec = std::make_error_code(std::errc::invalid_argument);
      return {};
    }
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
  if (status.role == QUORUMKIT_RAFT_LEADER) {
    role = Role::kLeader;
  } else if (status.role == QUORUMKIT_RAFT_CANDIDATE) {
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
          .leader_ready = status.role == QUORUMKIT_RAFT_LEADER && leader_barrier_ != 0 && applied_ >= leader_barrier_,
          .transferring = TransferInProgress(),
          .read_only = replica_->ReadOnly(status),
          .replication = role == Role::kLeader ? replica_->ReplicationView() : std::vector<PeerReplication>{}};
  return {};
}

std::error_code Driver::GetLogUsage(LogUsage& usage) const {
  Status status;
  if (auto ec = GetStatus(status)) return ec;

  const auto base = replica_->SnapshotPosition();
  const auto tip = status.last_log;
  if (base.index > applied_ || applied_ > tip.index) {
    return std::make_error_code(std::errc::state_not_recoverable);
  }

  LogUsage next{.snapshot = base, .applied = applied_, .tip = tip, .since_snapshot = {}, .waiting = {}};
  next.since_snapshot.entries = applied_ - base.index;
  next.waiting.entries = tip.index - applied_;
  if (changes_.latest_index > base.index) {
    next.changes = changes_;
    // A delayed cut may cover the first change and leave a later one.
    // Its age is unknown once the timestamp's own entry is gone.
    if (first_change_ <= base.index) next.changes->oldest_ms.reset();
  }

  // A published image can lead the physical prefix during recovery.
  // Subtract the store's count at the cut before charging applied bytes.
  const auto cut = replica_->BytesThrough(base.index);
  const auto applied = base.index == applied_ ? cut : replica_->BytesThrough(applied_);
  const auto last = applied_ == tip.index ? applied : replica_->BytesThrough(tip.index);
  if (cut && applied && last && *cut <= *applied && *applied <= *last) {
    next.since_snapshot.bytes = *applied - *cut;
    next.waiting.bytes = *last - *applied;
  }

  usage = next;
  return {};
}

uint64_t Driver::AppliedIndex() const { return applied_; }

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
  if (status.role == QUORUMKIT_RAFT_FOLLOWER) {
    if (auto peer = replica_->KnownLeader()) {
      current = Following{.peer = std::move(*peer), .term = status.hard_state.term};
    }
  }

  if (current != following_) {
    following_ = std::move(current);
    following_changed_(following_);
  }
}

void Driver::ObserveRoleChange(const Status& before, const Status& after, bool reset_election) {
  const bool stepped_down = before.role == QUORUMKIT_RAFT_LEADER && after.role != QUORUMKIT_RAFT_LEADER;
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

  if (after.role != QUORUMKIT_RAFT_FOLLOWER) {
    campaign_deadline_.reset();
  }

  if (after.role != QUORUMKIT_RAFT_CANDIDATE && after.pre_vote_term == 0) {
    pending_votes_.clear();
  }

  ObserveFollowing(after);
}

std::error_code Driver::StartLeadership() {
  last_contact_.clear();

  // Committing an entry in our term also commits the prefix we inherited.
  // Reads wait until the application has reached this entry.
  const bool first = options_.record_initial_voters && replica_->ConfigurationIndex() == 0;
  const auto kind = first ? EntryKind::kConfiguration : EntryKind::kNoOp;
  LogPosition barrier;
  if (auto ec = replica_->AppendLocal(kind, {}, barrier)) {
    stop_error_ = ec;
    outgoing_.clear();
    return ec;
  }

  leader_barrier_ = barrier.index;
  return {};
}

void Driver::UpdateQuorumDeadline(bool became_leader) {
  const auto configuration = replica_->ConfigurationIndex();
  const bool entered_joint =
      configuration != quorum_configuration_index_ && !replica_->LatestVoters().old_peers.empty();

  if (entered_joint) {
    // We sampled the clock before writing the joint entry. Start the timeout
    // on the next tick so both sets of voters get a full interval to reply.
    quorum_deadline_.reset();
  } else if (became_leader) {
    quorum_deadline_ = detail::After(now_, options_.election_timeout_ms);
  }

  quorum_configuration_index_ = configuration;
}

// A failed write can leave memory and disk out of sync. Drop every
// queued request and report the original error until the host reopens.
void Driver::StopEvent(std::error_code error) {
  stop_error_ = error;
  transfer_.reset();
  catchup_deadline_.reset();
  outgoing_.clear();
  pending_votes_.clear();
}

std::error_code Driver::EndEvent(Status before, std::error_code result, bool reset_election) {
  Status after;
  if (auto ec = GetStatus(after)) {
    StopEvent(result ? result : ec);
    return stop_error_;
  }

  // A request can advance the term even if the operation fails.
  ObserveRoleChange(before, after, reset_election);
  if (result) {
    return result;
  }

  const bool became_leader = before.role != QUORUMKIT_RAFT_LEADER && after.role == QUORUMKIT_RAFT_LEADER;
  if (became_leader) {
    if (auto ec = StartLeadership()) {
      return ec;
    }
  }

  if (after.role == QUORUMKIT_RAFT_LEADER) {
    UpdateQuorumDeadline(became_leader);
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

  if (after.role == QUORUMKIT_RAFT_CANDIDATE &&
      (before.role != after.role || before.hard_state.term != after.hard_state.term)) {
    return QueueVotes(false);
  }

  if (after.pre_vote_term != 0 && before.pre_vote_round != after.pre_vote_round) {
    return QueueVotes(true);
  }

  return {};
}

std::error_code Driver::ApplyCommitted() {
  while (applied_ < replica_->CommitIndex()) {
    const auto index = applied_ + 1;
    LogEntry record;

    auto ec = replica_->ReadCommitted(index, record);
    const auto kind = record.kind;
    if (!ec) {
      ec = apply_(index, std::move(record));
    }

    if (ec) {
      stop_error_ = ec;
      outgoing_.clear();
      return ec;
    }

    // A voter change affects the next snapshot even when no command
    // reached the application. A no-op leaves the age clock alone.
    if (kind != EntryKind::kNoOp) {
      if (changes_.latest_index <= replica_->SnapshotPosition().index) {
        first_change_ = index;
        changes_.oldest_ms = replica_->FromReopen(index) ? std::nullopt : std::optional{now_};
      }
      changes_.latest_index = index;
    }
    applied_ = index;
  }

  return {};
}

std::error_code Driver::CheckLeader(uint64_t expected_term, Status before) const {
  if (before.role != QUORUMKIT_RAFT_LEADER || before.hard_state.term != expected_term) {
    return std::make_error_code(std::errc::operation_not_permitted);
  }

  if (transfer_) {
    return std::make_error_code(std::errc::operation_in_progress);
  }

  return {};
}

std::error_code Driver::SetReadOnly(bool read_only) {
  if (auto ec = StoreReady()) {
    return ec;
  }

  return replica_->SetReadOnly(read_only);
}

}  // namespace quorumkit::raft
