#include <utility>

#include "packets.hpp"
#include "replica_state.hpp"

// B says yes to A's pre-vote and loses power. Has B promised A its vote?
// A pre-vote just asks whether an election could succeed. On a real vote,
// ReplicaState::Vote saves any change of term or vote before we encode the
// reply (Raft paper, Figure 2 and Ongaro's thesis, §9.6).

namespace quorumkit::braft {

std::error_code FollowerReceiver::PreVote(std::string_view request, std::string& response) {
  return VotePacket(request, response, true, nullptr);
}

std::error_code FollowerReceiver::RequestVote(std::string_view request, std::string& response, bool* granted) {
  return VotePacket(request, response, false, granted);
}

std::error_code FollowerReceiver::VotePacket(std::string_view request, std::string& response, bool pre_vote,
                                             bool* granted) {
  raft::Status status;
  if (auto ec = GetStatus(status)) {
    return ec;
  }

  raft::protocol::VoteRequest vote;
  if (auto ec = detail::DecodeVote(request, vote)) {
    return ec;
  }

  raft::protocol::VoteResponse reply;
  if (auto ec = state_->Vote(vote, reply, pre_vote)) {
    return ec;
  }

  if (auto ec = detail::EncodeVoteReply(reply, response)) {
    return ec;
  }

  if (granted) {
    *granted = reply.granted;
  }

  return {};
}

std::error_code FollowerReceiver::MakeVoteRequest(std::string_view peer, VoteCall& call) const {
  return MakeElectionPacket(peer, false, call);
}

std::error_code FollowerReceiver::MakePreVoteRequest(std::string_view peer, VoteCall& call) const {
  return MakeElectionPacket(peer, true, call);
}

std::error_code FollowerReceiver::MakeElectionPacket(std::string_view peer, bool pre_vote, VoteCall& call) const {
  raft::protocol::VoteRequest request;
  uint64_t round;
  if (auto ec = state_->MakeElectionRequest(peer, pre_vote, request, round)) {
    return ec;
  }

  // Several pre-vote rounds can ask about the same term. Keep the round
  // with the call so a late yes counts only in its original round.
  VoteCall next{.term = request.term, .body = {}, .round = round};
  if (auto ec = detail::EncodeVote(request, next.body)) {
    return ec;
  }

  call = std::move(next);
  return {};
}

std::error_code FollowerReceiver::ReceiveVoteReply(std::string_view peer, uint64_t request_term,
                                                   std::string_view response, raft::Status& status) {
  return ReceiveElectionPacket(peer, std::nullopt, request_term, response, status);
}

std::error_code FollowerReceiver::ReceivePreVoteReply(std::string_view peer, uint64_t round, uint64_t request_term,
                                                      std::string_view response, raft::Status& status) {
  return ReceiveElectionPacket(peer, round, request_term, response, status);
}

std::error_code FollowerReceiver::ReceiveElectionPacket(std::string_view peer, std::optional<uint64_t> round,
                                                        uint64_t request_term, std::string_view response,
                                                        raft::Status& status) {
  raft::Status current;
  if (auto ec = GetStatus(current)) {
    return ec;
  }

  raft::protocol::VoteResponse vote;
  if (auto ec = detail::DecodeVoteReply(response, vote)) {
    return ec;
  }

  return state_->ReceiveElectionReply(peer, round, request_term, vote, status);
}

}  // namespace quorumkit::braft
