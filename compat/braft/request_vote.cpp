#include <utility>

#include "quorumkit/braft/follower_receiver.hpp"
#include "replica_state.hpp"
#include "request_vote.pb.h"

namespace quorumkit::braft {
namespace {

namespace wire = compat::wire;

constexpr std::size_t kMaxVoteMessageSize = 4096;

std::error_code Invalid() { return std::make_error_code(std::errc::invalid_argument); }

template <typename Message>
bool Parse(std::string_view body, Message& message) {
  return body.size() <= kMaxVoteMessageSize && message.ParseFromArray(body.data(), static_cast<int>(body.size()));
}

template <typename Message>
std::error_code Encode(const Message& message, std::string& body) {
  std::string encoded;
  if (!message.SerializeToString(&encoded)) {
    return std::make_error_code(std::errc::io_error);
  }

  body = std::move(encoded);
  return {};
}

}  // namespace

std::error_code FollowerReceiver::PreVote(std::string_view request, std::string& response) {
  return VotePacket(request, response, true, nullptr);
}

std::error_code FollowerReceiver::RequestVote(std::string_view request, std::string& response, bool* granted) {
  return VotePacket(request, response, false, granted);
}

std::error_code FollowerReceiver::VotePacket(std::string_view request, std::string& response, bool pre_vote,
                                             bool* granted) {
  Status status;
  if (auto ec = GetStatus(status)) {
    return ec;
  }

  wire::RequestVoteRequest message;
  if (!Parse(request, message) || message.term() < 0 || message.last_log_term() < 0 || message.last_log_index() < 0) {
    return Invalid();
  }

  const protocol::VoteRequest vote{
      .route = {.group = message.group_id(), .from = message.server_id(), .to = message.peer_id()},
      .term = static_cast<uint64_t>(message.term()),
      .last_log = {.term = static_cast<uint64_t>(message.last_log_term()),
                   .index = static_cast<uint64_t>(message.last_log_index())}};
  protocol::VoteResponse reply;
  if (auto ec = state_->Vote(vote, reply, pre_vote)) {
    return ec;
  }

  wire::RequestVoteResponse encoded;
  encoded.set_term(static_cast<int64_t>(reply.term));
  encoded.set_granted(reply.granted);
  if (reply.previous_term) {
    encoded.set_previous_term(static_cast<int64_t>(*reply.previous_term));
  }

  if (auto ec = Encode(encoded, response)) {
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
  protocol::VoteRequest request;
  uint64_t round;
  if (auto ec = state_->MakeElectionRequest(peer, pre_vote, request, round)) {
    return ec;
  }

  wire::RequestVoteRequest encoded;
  encoded.set_group_id(request.route.group);
  encoded.set_server_id(request.route.from);
  encoded.set_peer_id(request.route.to);
  encoded.set_term(static_cast<int64_t>(request.term));
  encoded.set_last_log_term(static_cast<int64_t>(request.last_log.term));
  encoded.set_last_log_index(static_cast<int64_t>(request.last_log.index));

  VoteCall next{.term = request.term, .body = {}, .round = round};
  if (auto ec = Encode(encoded, next.body)) {
    return ec;
  }

  call = std::move(next);
  return {};
}

std::error_code FollowerReceiver::ReceiveVoteReply(std::string_view peer, uint64_t request_term,
                                                   std::string_view response, Status& status) {
  return ReceiveElectionPacket(peer, std::nullopt, request_term, response, status);
}

std::error_code FollowerReceiver::ReceivePreVoteReply(std::string_view peer, uint64_t round, uint64_t request_term,
                                                      std::string_view response, Status& status) {
  return ReceiveElectionPacket(peer, round, request_term, response, status);
}

std::error_code FollowerReceiver::ReceiveElectionPacket(std::string_view peer, std::optional<uint64_t> round,
                                                        uint64_t request_term, std::string_view response,
                                                        Status& status) {
  if (auto ec = GetStatus(status)) {
    return ec;
  }

  wire::RequestVoteResponse message;
  if (!Parse(response, message) || message.term() < 0) {
    return Invalid();
  }

  const protocol::VoteResponse vote{
      .term = static_cast<uint64_t>(message.term()), .granted = message.granted(), .previous_term = {}};
  return state_->ReceiveElectionReply(peer, round, request_term, vote, status);
}

}  // namespace quorumkit::braft
