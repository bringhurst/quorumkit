#include <utility>

#include "quorumkit/raft/driver.hpp"
#include "replica_state.hpp"

namespace quorumkit::raft {

// Alice put Steve on the cover. Can the north office still tell Bob it's Steve?
// The other two desks could have elected a leader and changed the cover.
// Follow the no-op, fresh quorum and lease checks below. Each has to rule out
// an earlier change of leader (Ongaro's thesis, §6.4).

std::error_code Driver::CheckApplied(std::string_view group, LogPosition position) const {
  if (auto ec = StoreReady()) {
    return ec;
  }

  return replica_->CheckApplied(group, position, applied_);
}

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

std::error_code Driver::AppendReadBarrier(TimeMs now, uint64_t expected_term, ReadBarrier& barrier) {
  barrier = {};
  LogPosition position;
  const Proposal barrier_entry{expected_term, {}};
  if (auto ec = AppendProposals(now, EntryKind::kNoOp, {&barrier_entry, 1}, position, {})) {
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
  return BeginRound(now, expected_term, ReadSubject::kApplication, read);
}

std::error_code Driver::BeginRound(TimeMs now, uint64_t expected_term, ReadSubject subject, ReadQuorum& read) {
  Status before;
  if (auto ec = BeginEvent(now, before)) {
    return ec;
  }

  if (auto ec = CheckLeader(expected_term, before)) {
    return ec;
  }

  // An operator can ask which learners are catching up. The current
  // voters still form the only quorum until the joint entry is written.
  if (replica_->PendingConfiguration() || (subject == ReadSubject::kApplication && replica_->CatchingUpVoters())) {
    return std::make_error_code(std::errc::operation_in_progress);
  }

  if (leader_barrier_ == 0 || applied_ < leader_barrier_) {
    return std::make_error_code(std::errc::resource_unavailable_try_again);
  }

  // An old reply can arrive during this read. Count only requests
  // numbered after this point so each voter heard from us during the read.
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
  return CheckRound(read, ReadSubject::kApplication);
}

std::error_code Driver::CheckRound(const ReadQuorum& read, ReadSubject subject) const {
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

  if (read.configuration_ != replica_->ConfigurationIndex() || replica_->PendingConfiguration() ||
      (subject == ReadSubject::kApplication && replica_->CatchingUpVoters())) {
    return std::make_error_code(std::errc::operation_not_permitted);
  }

  // Both waits matter. Followers can confirm our term while the application
  // is still working through edits that committed before the read began.
  if (applied_ < read.commit_ || !replica_->HasReadQuorum(read.sent_through_)) {
    return std::make_error_code(std::errc::resource_unavailable_try_again);
  }

  return {};
}

std::error_code Driver::BeginMembershipRead(TimeMs now, uint64_t expected_term, MembershipRead& read) {
  read = {};
  if (auto ec = StoreReady()) {
    return ec;
  }

  // A log barrier uses the quorum for its own entry, including both
  // majorities in joint consensus (Ongaro's thesis, §4.3 and §6.4).
  if (replica_->PendingConfiguration()) {
    return AppendReadBarrier(now, expected_term, read.fence_.emplace<ReadBarrier>());
  }

  return BeginRound(now, expected_term, ReadSubject::kMembership, std::get<ReadQuorum>(read.fence_));
}

std::error_code Driver::CheckMembershipRead(const MembershipRead& read, MembershipView& view) const {
  const auto* round = std::get_if<ReadQuorum>(&read.fence_);
  const auto ec =
      round ? CheckRound(*round, ReadSubject::kMembership) : CheckReadBarrier(std::get<ReadBarrier>(read.fence_));

  if (ec) {
    return ec;
  }

  return replica_->ReadMembership(applied_, view);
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

}  // namespace quorumkit::raft
