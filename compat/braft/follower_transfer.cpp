#include <utility>

#include "packets.hpp"
#include "replica_state.hpp"

namespace quorumkit::braft {

std::error_code FollowerReceiver::TimeoutNow(const RpcPacket& request, RpcPacket& response) {
  raft::protocol::TransferRequest transfer;
  if (auto ec = detail::DecodeTransfer(request, transfer)) {
    return ec;
  }

  raft::protocol::TransferResponse result;
  if (auto ec = state_->ReceiveTransfer(transfer, result)) {
    return ec;
  }

  return detail::EncodeTransferReply(result, response);
}

std::error_code FollowerReceiver::MakeTimeoutNow(std::string_view peer, RpcPacket& request) const {
  raft::protocol::TransferRequest transfer;
  if (auto ec = state_->BuildTransfer(peer, transfer)) {
    return ec;
  }

  return detail::EncodeTransfer(transfer, request);
}

std::error_code FollowerReceiver::FinishTimeoutNow(const RpcPacket& response) {
  raft::protocol::TransferResponse reply;
  if (auto ec = detail::DecodeTransferReply(response, reply)) {
    return ec;
  }

  return state_->CompleteTransfer(reply);
}

}  // namespace quorumkit::braft
