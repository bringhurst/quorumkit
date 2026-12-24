#include <limits>
#include <utility>

#include "packets.hpp"
#include "peer_lists.hpp"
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

std::error_code DecodeVote(std::string_view body, raft::protocol::VoteRequest& request) {
  wire::RequestVoteRequest message;
  if (!Parse(body, message) || message.term() < 0 || message.last_log_term() < 0 || message.last_log_index() < 0) {
    return Invalid();
  }

  std::optional<raft::protocol::LeaderDisruption> disruption;
  if (message.has_disrupted_leader()) {
    const auto& leader = message.disrupted_leader();
    if (!ValidId(leader.peer_id()) || leader.term() < 0) {
      return Invalid();
    }

    disruption =
        raft::protocol::LeaderDisruption{.peer = leader.peer_id(), .term = static_cast<uint64_t>(leader.term())};
  }

  request = {.route = {.group = message.group_id(), .from = message.server_id(), .to = message.peer_id()},
             .term = static_cast<uint64_t>(message.term()),
             .last_log = {.term = static_cast<uint64_t>(message.last_log_term()),
                          .index = static_cast<uint64_t>(message.last_log_index())},
             .disrupted_leader = std::move(disruption)};
  return {};
}

std::error_code EncodeVote(const raft::protocol::VoteRequest& request, std::string& body) {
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

std::error_code EncodeVoteReply(const raft::protocol::VoteResponse& response, std::string& body) {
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

std::error_code DecodeVoteReply(std::string_view body, raft::protocol::VoteResponse& response) {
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

}  // namespace quorumkit::braft
