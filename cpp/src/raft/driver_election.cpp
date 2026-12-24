#include <algorithm>
#include <set>
#include <utility>

#include "driver_internal.hpp"
#include "quorumkit/raft/driver.hpp"

namespace quorumkit::raft {
namespace detail {

struct VoteTicket {};

}  // namespace detail

namespace {

std::set<std::string> Voters(const VoterConfiguration& configuration) {
  std::set<std::string> peers(configuration.peers.begin(), configuration.peers.end());
  peers.insert(configuration.old_peers.begin(), configuration.old_peers.end());
  return peers;
}

}  // namespace

std::optional<TimeMs> Driver::NextDeadline() const {
  Status status;
  if (GetStatus(status)) {
    return std::nullopt;
  }

  if (status.role != QUORUMKIT_RAFT_LEADER) {
    return ElectionDeadline();
  }

  auto deadline = std::min(heartbeat_deadline_, quorum_deadline_.value_or(now_));
  if (transfer_) {
    deadline = std::min(deadline, transfer_->deadline);
  }

  return catchup_deadline_ ? std::min(deadline, *catchup_deadline_) : deadline;
}

void Driver::ResetElection() {
  // SplitMix64 gives each peer a repeatable sequence for replaying elections.
  random_state_ += 0x9e3779b97f4a7c15ULL;
  auto sample = random_state_;
  sample = (sample ^ (sample >> 30)) * 0xbf58476d1ce4e5b9ULL;
  sample = (sample ^ (sample >> 27)) * 0x94d049bb133111ebULL;
  sample ^= sample >> 31;

  const auto jitter = sample % (static_cast<uint64_t>(options_.election_jitter_ms) + 1);
  election_deadline_ = detail::After(now_, options_.election_timeout_ms + jitter);
}

TimeMs Driver::ElectionDeadline() const {
  auto deadline = std::min(election_deadline_, campaign_deadline_.value_or(election_deadline_));
  if (options_.voter_holdoff_ms != 0) {
    deadline = std::max(deadline, detail::After(vote_wait_started_, options_.voter_holdoff_ms));
  }

  return deadline;
}

bool Driver::HoldingVotes() const { return now_ - vote_wait_started_ < options_.voter_holdoff_ms; }

std::error_code Driver::CheckQuorum() {
  std::vector<std::string_view> contacts;
  for (const auto& [peer, sent] : last_contact_) {
    if (now_ - sent < options_.election_timeout_ms) {
      contacts.push_back(peer);
    }
  }

  quorum_deadline_ = detail::After(now_, options_.heartbeat_ms);
  return replica_->CheckLeaderQuorum(contacts);
}

std::error_code Driver::Tick(TimeMs now) {
  Status before;
  if (auto ec = BeginEvent(now, before)) {
    return ec;
  }

  if (before.role == QUORUMKIT_RAFT_LEADER) {
    if (!quorum_deadline_) {
      quorum_deadline_ = detail::After(now, options_.election_timeout_ms);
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

    return before.role == QUORUMKIT_RAFT_LEADER && now >= heartbeat_deadline_ ? QueueAppends() : std::error_code{};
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
  if (!detail::ValidTiming(timeout_ms, heartbeat_ms)) {
    return std::make_error_code(std::errc::invalid_argument);
  }

  Status status;
  if (auto ec = BeginEvent(now, status)) {
    return ec;
  }

  if (campaign && status.role != QUORUMKIT_RAFT_FOLLOWER) {
    return std::make_error_code(std::errc::operation_not_permitted);
  }

  options_.election_timeout_ms = timeout_ms;
  options_.election_jitter_ms = jitter_ms;
  options_.heartbeat_ms = heartbeat_ms;
  if (status.role == QUORUMKIT_RAFT_LEADER) {
    const auto deadline = detail::After(now, heartbeat_ms);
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

std::error_code Driver::ReceiveVote(TimeMs now, const protocol::VoteRequest& request, bool pre_vote,
                                    protocol::VoteResponse& reply) {
  Status before;
  if (auto ec = BeginEvent(now, before)) {
    return ec;
  }

  protocol::VoteResponse response{};
  const auto result = replica_->Vote(request, response, pre_vote, HoldingVotes());

  // A pre-vote promises nothing. Resetting the timer for one would let
  // a peer postpone elections without ever starting a real campaign.
  if (auto ec = EndEvent(before, result, !pre_vote && response.granted)) {
    return ec;
  }

  reply = response;
  return {};
}

}  // namespace quorumkit::raft
