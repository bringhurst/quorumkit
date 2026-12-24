#include <limits>
#include <utility>

#include "driver_internal.hpp"
#include "quorumkit/raft/driver.hpp"

namespace quorumkit::raft {

// A and B can still commit while C is down. What if we add D before it
// can answer? A and B fall one vote short of a majority of four. Give D
// time to catch up. If we cancel at this stage, A and B still form a
// majority of the original three (Ongaro's thesis, §4.2.1).
void Driver::ResetVoterCatchup() {
  const auto timeout =
      options_.voter_catchup_timeout_ms == 0 ? options_.election_timeout_ms : options_.voter_catchup_timeout_ms;
  catchup_deadline_ = detail::After(now_, timeout);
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

  transfer_ = Transfer{
      .peer = std::move(*peer), .id = ++transfer_id_, .deadline = detail::After(now_, options_.election_timeout_ms)};
  if (auto ec = QueueTransfer(expected_term)) {
    transfer_.reset();
    return ec;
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
    // Wait for the target to match the last entry before sending TimeoutNow.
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

}  // namespace quorumkit::raft
