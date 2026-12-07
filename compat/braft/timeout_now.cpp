#include <limits>
#include <utility>

#include "packets.hpp"
#include "replica_state.hpp"
#include "snapshot_transfer.pb.h"

namespace quorumkit::braft {
namespace {

namespace wire = compat::wire;

constexpr std::size_t kMaxMessageBytes = 4096;
constexpr uint64_t kMaxWireTerm = std::numeric_limits<int64_t>::max();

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

namespace detail {

std::error_code DecodeTransfer(const RpcPacket& packet, protocol::TransferRequest& request) {
  wire::TimeoutNowRequest message;
  if (!Decode(packet, message) || message.term() <= 0) {
    return std::make_error_code(std::errc::invalid_argument);
  }

  request = {.route = {.group = message.group_id(), .from = message.server_id(), .to = message.peer_id()},
             .term = static_cast<uint64_t>(message.term()),
             .old_leader_stepped_down = message.has_old_leader_stepped_down()
                                            ? std::optional{message.old_leader_stepped_down()}
                                            : std::nullopt};
  return {};
}

std::error_code EncodeTransferReply(const protocol::TransferResponse& response, RpcPacket& packet) {
  if (response.term > kMaxWireTerm) {
    return std::make_error_code(std::errc::invalid_argument);
  }

  wire::TimeoutNowResponse message;
  message.set_term(static_cast<int64_t>(response.term));
  message.set_success(response.accepted);
  return Encode(message, packet);
}

std::error_code EncodeTransfer(const protocol::TransferRequest& request, RpcPacket& packet) {
  if (request.term == 0 || request.term > kMaxWireTerm) {
    return std::make_error_code(std::errc::invalid_argument);
  }

  wire::TimeoutNowRequest message;
  message.set_group_id(request.route.group);
  message.set_server_id(request.route.from);
  message.set_peer_id(request.route.to);
  message.set_term(static_cast<int64_t>(request.term));
  if (request.old_leader_stepped_down) {
    message.set_old_leader_stepped_down(*request.old_leader_stepped_down);
  }

  return Encode(message, packet);
}

std::error_code DecodeTransferReply(const RpcPacket& packet, protocol::TransferResponse& response) {
  wire::TimeoutNowResponse message;
  if (!Decode(packet, message) || message.term() < 0) {
    return std::make_error_code(std::errc::invalid_argument);
  }

  response = {.term = static_cast<uint64_t>(message.term()), .accepted = message.success()};
  return {};
}

}  // namespace detail

std::error_code FollowerReceiver::TimeoutNow(const RpcPacket& request, RpcPacket& response) {
  protocol::TransferRequest transfer;
  if (auto ec = detail::DecodeTransfer(request, transfer)) {
    return ec;
  }

  protocol::TransferResponse result;
  if (auto ec = state_->ReceiveTransfer(transfer, result)) {
    return ec;
  }

  return detail::EncodeTransferReply(result, response);
}

std::error_code FollowerReceiver::MakeTimeoutNow(std::string_view peer, RpcPacket& request) const {
  protocol::TransferRequest transfer;
  if (auto ec = state_->BuildTransfer(peer, transfer)) {
    return ec;
  }

  return detail::EncodeTransfer(transfer, request);
}

std::error_code FollowerReceiver::FinishTimeoutNow(const RpcPacket& response) {
  protocol::TransferResponse reply;
  if (auto ec = detail::DecodeTransferReply(response, reply)) {
    return ec;
  }

  return state_->CompleteTransfer(reply);
}

}  // namespace quorumkit::braft
