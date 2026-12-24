#include <algorithm>
#include <utility>

#include "quorumkit/raft/driver.hpp"
#include "replica_state.hpp"

namespace quorumkit::raft {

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

      return status.role == QUORUMKIT_RAFT_CANDIDATE && status.hard_state.term == token.term;
    }
    case RequestKind::kAppend:
      return status.role == QUORUMKIT_RAFT_LEADER && replica_->HasPendingAppend(token.peer, token.id);
    case RequestKind::kSnapshot:
      return status.role == QUORUMKIT_RAFT_LEADER && replica_->HasPendingSnapshot(token.peer, token.id);
    case RequestKind::kTransfer:
      return status.role == QUORUMKIT_RAFT_LEADER && transfer_ && now < transfer_->deadline &&
             token.id == transfer_->id && token.peer == transfer_->peer && token.term == status.hard_state.term;
  }

  return false;
}

std::error_code Driver::Complete(TimeMs now, const RequestToken& token, const Reply* reply) {
  return Complete(now, token, reply, token.queued_at);
}

std::error_code Driver::Complete(TimeMs now, const RequestToken& token, const Reply* reply, TimeMs transport_send_ms) {
  // A reopened driver can reuse a term and request number. Discard a
  // previous driver's reply before its timestamp can advance our clock.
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
        // A delayed reply tells us the peer was alive when it processed
        // the request. Use the queue time as the earliest possible contact.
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

}  // namespace quorumkit::raft
