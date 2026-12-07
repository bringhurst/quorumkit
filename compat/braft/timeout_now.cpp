#include <algorithm>
#include <limits>
#include <utility>

#include "peer_lists.hpp"
#include "quorumkit/braft/follower_receiver.hpp"
#include "snapshot_transfer.pb.h"

namespace quorumkit::braft {
namespace {

namespace wire = compat::wire;

constexpr std::size_t kMaxMessageBytes = 4096;

std::error_code Invalid() { return std::make_error_code(std::errc::invalid_argument); }

std::error_code NotLeader() { return std::make_error_code(std::errc::operation_not_permitted); }

std::error_code Encode(const google::protobuf::Message& message, RpcPacket& packet) {
  if (message.ByteSizeLong() > kMaxMessageBytes) {
    return std::make_error_code(std::errc::message_size);
  }

  RpcPacket encoded;
  if (!message.SerializeToString(&encoded.body)) {
    return std::make_error_code(std::errc::io_error);
  }

  packet = std::move(encoded);
  return {};
}

}  // namespace

std::error_code FollowerReceiver::TimeoutNow(const RpcPacket& request, RpcPacket& response) {
  Status status;
  if (auto ec = GetStatus(status)) {
    return ec;
  }

  wire::TimeoutNowRequest message;
  if (!request.attachment.empty() || request.body.size() > kMaxMessageBytes || !message.ParseFromString(request.body) ||
      message.group_id() != options_.group_id || message.peer_id() != options_.local_peer || message.term() <= 0 ||
      !detail::ValidId(message.server_id()) || message.server_id() == options_.local_peer) {
    return Invalid();
  }

  bool accepted = false;
  const auto term = static_cast<uint64_t>(message.term());
  const auto is_self = [&](const auto& peer) { return peer == options_.local_peer; };
  if (term > durable_.term) {
    if (auto ec = ObserveHigherTerm(term)) {
      return ec;
    }
  } else if (term == durable_.term && status.role == QUORUMKIT_FOLLOWER && heard_leader_term_ == term &&
             heard_leader_ == message.server_id() && durable_.term < std::numeric_limits<int64_t>::max() &&
             (std::ranges::any_of(voters_.peers, is_self) || std::ranges::any_of(voters_.old_peers, is_self))) {
    if (auto ec = BeginCampaign(status)) {
      return ec;
    }

    accepted = true;
  }

  wire::TimeoutNowResponse reply;
  reply.set_term(static_cast<int64_t>(durable_.term));
  reply.set_success(accepted);
  return Encode(reply, response);
}

std::error_code FollowerReceiver::MakeTimeoutNow(std::string_view peer, RpcPacket& request) const {
  Status status;
  if (auto ec = GetStatus(status)) {
    return ec;
  }

  if (status.role != QUORUMKIT_LEADER) {
    return NotLeader();
  }

  if (catching_up_ || !voters_.old_peers.empty() || configuration_index_ > committed_) {
    return std::make_error_code(std::errc::operation_in_progress);
  }

  const auto remote = progress_.find(peer);
  if (remote == progress_.end()) {
    return Invalid();
  }

  if (!remote->second.confirmed || remote->second.matched < status.last_log.index) {
    return std::make_error_code(std::errc::resource_unavailable_try_again);
  }

  wire::TimeoutNowRequest message;
  message.set_group_id(options_.group_id);
  message.set_server_id(options_.local_peer);
  message.set_peer_id(remote->first);
  message.set_term(static_cast<int64_t>(durable_.term));
  message.set_old_leader_stepped_down(false);
  return Encode(message, request);
}

std::error_code FollowerReceiver::FinishTimeoutNow(const RpcPacket& response) {
  Status status;
  if (auto ec = GetStatus(status)) {
    return ec;
  }

  wire::TimeoutNowResponse reply;
  if (!response.attachment.empty() || response.body.size() > kMaxMessageBytes ||
      !reply.ParseFromString(response.body) || reply.term() < 0) {
    return Invalid();
  }

  const auto term = static_cast<uint64_t>(reply.term());
  if (term > durable_.term) {
    return ObserveHigherTerm(term);
  }

  return {};
}

}  // namespace quorumkit::braft
