#include <limits>
#include <utility>

#include "packets.hpp"
#include "peer_lists.hpp"
#include "replica_state.hpp"
#include "request_vote.pb.h"

namespace quorumkit::braft {
namespace {

namespace wire = compat::wire;

constexpr std::size_t kMaxVoteMessageSize = 4096;
constexpr auto kMaxWireNumber = static_cast<uint64_t>(std::numeric_limits<int64_t>::max());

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

namespace detail {

std::error_code DecodeVote(std::string_view body, protocol::VoteRequest& request) {
  wire::RequestVoteRequest message;
  if (!Parse(body, message) || message.term() < 0 || message.last_log_term() < 0 || message.last_log_index() < 0) {
    return Invalid();
  }

  std::optional<protocol::LeaderDisruption> disruption;
  if (message.has_disrupted_leader()) {
    const auto& leader = message.disrupted_leader();
    if (!ValidId(leader.peer_id()) || leader.term() < 0) {
      return Invalid();
    }

    disruption = protocol::LeaderDisruption{.peer = leader.peer_id(), .term = static_cast<uint64_t>(leader.term())};
  }

  request = {.route = {.group = message.group_id(), .from = message.server_id(), .to = message.peer_id()},
             .term = static_cast<uint64_t>(message.term()),
             .last_log = {.term = static_cast<uint64_t>(message.last_log_term()),
                          .index = static_cast<uint64_t>(message.last_log_index())},
             .disrupted_leader = std::move(disruption)};
  return {};
}

std::error_code EncodeVote(const protocol::VoteRequest& request, std::string& body) {
  if (request.term > kMaxWireNumber || request.last_log.term > kMaxWireNumber ||
      request.last_log.index > kMaxWireNumber) {
    return Invalid();
  }

  wire::RequestVoteRequest encoded;
  encoded.set_group_id(request.route.group);
  encoded.set_server_id(request.route.from);
  encoded.set_peer_id(request.route.to);
  encoded.set_term(static_cast<int64_t>(request.term));
  encoded.set_last_log_term(static_cast<int64_t>(request.last_log.term));
  encoded.set_last_log_index(static_cast<int64_t>(request.last_log.index));
  if (request.disrupted_leader) {
    const auto& leader = *request.disrupted_leader;
    if (!ValidId(leader.peer) || leader.term > kMaxWireNumber) {
      return Invalid();
    }

    auto* disruption = encoded.mutable_disrupted_leader();
    disruption->set_peer_id(leader.peer);
    disruption->set_term(static_cast<int64_t>(leader.term));
  }

  return Encode(encoded, body);
}

std::error_code EncodeVoteReply(const protocol::VoteResponse& response, std::string& body) {
  if (response.term > kMaxWireNumber || response.previous_term.value_or(0) > kMaxWireNumber) {
    return Invalid();
  }

  wire::RequestVoteResponse encoded;
  encoded.set_term(static_cast<int64_t>(response.term));
  encoded.set_granted(response.granted);
  if (response.previous_term) {
    encoded.set_previous_term(static_cast<int64_t>(*response.previous_term));
  }

  if (response.disrupted) {
    encoded.set_disrupted(*response.disrupted);
  }

  if (response.rejected_by_lease) {
    encoded.set_rejected_by_lease(*response.rejected_by_lease);
  }

  return Encode(encoded, body);
}

std::error_code DecodeVoteReply(std::string_view body, protocol::VoteResponse& response) {
  wire::RequestVoteResponse message;
  if (!Parse(body, message) || message.term() < 0 || message.previous_term() < 0) {
    return Invalid();
  }

  response = {
      .term = static_cast<uint64_t>(message.term()),
      .granted = message.granted(),
      .previous_term =
          message.has_previous_term() ? std::optional{static_cast<uint64_t>(message.previous_term())} : std::nullopt,
      .disrupted = message.has_disrupted() ? std::optional{message.disrupted()} : std::nullopt,
      .rejected_by_lease = message.has_rejected_by_lease() ? std::optional{message.rejected_by_lease()} : std::nullopt};
  return {};
}

}  // namespace detail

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

  protocol::VoteRequest vote;
  if (auto ec = detail::DecodeVote(request, vote)) {
    return ec;
  }

  protocol::VoteResponse reply;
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
  protocol::VoteRequest request;
  uint64_t round;
  if (auto ec = state_->MakeElectionRequest(peer, pre_vote, request, round)) {
    return ec;
  }

  VoteCall next{.term = request.term, .body = {}, .round = round};
  if (auto ec = detail::EncodeVote(request, next.body)) {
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
  Status current;
  if (auto ec = GetStatus(current)) {
    return ec;
  }

  protocol::VoteResponse vote;
  if (auto ec = detail::DecodeVoteReply(response, vote)) {
    return ec;
  }

  return state_->ReceiveElectionReply(peer, round, request_term, vote, status);
}

}  // namespace quorumkit::braft
