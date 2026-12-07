#include <utility>

#include "quorumkit/braft/follower_receiver.hpp"
#include "replica_state.hpp"
#include "snapshot_transfer.pb.h"

namespace quorumkit::braft {
namespace {

namespace wire = compat::wire;

constexpr std::size_t kMaxMessageBytes = 4096;

template <typename Message>
bool Decode(const RpcPacket& packet, Message& message) {
  return packet.attachment.empty() && packet.body.size() <= kMaxMessageBytes && message.ParseFromString(packet.body);
}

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
  wire::TimeoutNowRequest message;
  if (!Decode(request, message) || message.term() <= 0) {
    return std::make_error_code(std::errc::invalid_argument);
  }

  protocol::TransferResponse result;
  const protocol::TransferRequest transfer{
      .route = {.group = message.group_id(), .from = message.server_id(), .to = message.peer_id()},
      .term = static_cast<uint64_t>(message.term())};
  if (auto ec = state_->ReceiveTransfer(transfer, result)) {
    return ec;
  }

  wire::TimeoutNowResponse reply;
  reply.set_term(static_cast<int64_t>(result.term));
  reply.set_success(result.accepted);
  return Encode(reply, response);
}

std::error_code FollowerReceiver::MakeTimeoutNow(std::string_view peer, RpcPacket& request) const {
  protocol::TransferRequest transfer;
  if (auto ec = state_->BuildTransfer(peer, transfer)) {
    return ec;
  }

  wire::TimeoutNowRequest message;
  message.set_group_id(transfer.route.group);
  message.set_server_id(transfer.route.from);
  message.set_peer_id(transfer.route.to);
  message.set_term(static_cast<int64_t>(transfer.term));
  message.set_old_leader_stepped_down(false);
  return Encode(message, request);
}

std::error_code FollowerReceiver::FinishTimeoutNow(const RpcPacket& response) {
  wire::TimeoutNowResponse reply;
  if (!Decode(response, reply) || reply.term() < 0) {
    return std::make_error_code(std::errc::invalid_argument);
  }

  return state_->CompleteTransfer({.term = static_cast<uint64_t>(reply.term()), .accepted = reply.success()});
}

}  // namespace quorumkit::braft
