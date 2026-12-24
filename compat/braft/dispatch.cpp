#include <utility>

#include "packets.hpp"
#include "quorumkit/braft/snapshot_rpc.hpp"

// The connection belongs to B. The packet names C as the leader. Can it
// advance our term? When the transport passes B's identity, ReceivePacket
// checks the name before calling the driver. A mismatch leaves Raft alone.
// A transport that omits the identity must check the sender itself.

namespace quorumkit::braft::detail {
namespace {

std::error_code Invalid() { return std::make_error_code(std::errc::invalid_argument); }

}  // namespace

std::error_code EncodeSnapshotReply(const raft::protocol::SnapshotResponse& response, RpcPacket& packet) {
  return EncodeInstallResponse({.term = static_cast<int64_t>(response.term), .success = response.success}, packet);
}

std::error_code DecodeSnapshotReply(const RpcPacket& packet, raft::protocol::SnapshotResponse& response) {
  InstallSnapshotResponse reply;
  if (auto ec = DecodeInstallResponse(packet, reply)) {
    return ec;
  }

  response = {.term = static_cast<uint64_t>(reply.term), .success = reply.success};
  return {};
}

std::error_code EncodePacket(const raft::OutboundRequest& out, RpcMethod& method, RpcPacket& packet) {
  switch (out.token.kind) {
    case raft::RequestKind::kPreVote:
    case raft::RequestKind::kVote:
      method = out.token.kind == raft::RequestKind::kPreVote ? RpcMethod::kPreVote : RpcMethod::kRequestVote;
      return EncodeVote(std::get<raft::protocol::VoteRequest>(out.request), packet.body);
    case raft::RequestKind::kAppend:
      method = RpcMethod::kAppendEntries;
      return EncodeAppend(std::get<raft::protocol::AppendRequest>(out.request), packet.body, packet.attachment);
    case raft::RequestKind::kTransfer:
      method = RpcMethod::kTimeoutNow;
      return EncodeTransfer(std::get<raft::protocol::TransferRequest>(out.request), packet);
    case raft::RequestKind::kSnapshot:
      // The braft transport opens a file reader. Java sends an image in
      // the request. Each transport builds its own packet for that step.
      return std::make_error_code(std::errc::operation_not_supported);
  }

  return Invalid();
}

std::error_code DecodeReply(raft::RequestKind kind, const RpcPacket& packet, raft::Reply& reply) {
  if (kind != raft::RequestKind::kSnapshot && !packet.attachment.empty()) {
    return std::make_error_code(std::errc::bad_message);
  }

  switch (kind) {
    case raft::RequestKind::kPreVote:
    case raft::RequestKind::kVote:
      return DecodeVoteReply(packet.body, reply.emplace<raft::protocol::VoteResponse>());
    case raft::RequestKind::kAppend:
      return DecodeAppendReply(packet.body, reply.emplace<raft::protocol::AppendResponse>());
    case raft::RequestKind::kSnapshot:
      return DecodeSnapshotReply(packet, reply.emplace<raft::protocol::SnapshotResponse>());
    case raft::RequestKind::kTransfer:
      return DecodeTransferReply(packet, reply.emplace<raft::protocol::TransferResponse>());
  }

  return Invalid();
}

std::error_code ReceivePacket(raft::Driver& driver, raft::TimeMs now, RpcMethod method, const RpcPacket& request,
                              RpcPacket& response, AppendEntriesLimits limits, std::optional<std::string_view> sender) {
  if (method != RpcMethod::kAppendEntries && !request.attachment.empty()) {
    return Invalid();
  }

  RpcPacket packet;
  switch (method) {
    case RpcMethod::kPreVote:
    case RpcMethod::kRequestVote: {
      raft::protocol::VoteRequest vote;
      if (auto ec = DecodeVote(request.body, vote)) {
        return ec;
      }

      if (sender && vote.route.from != *sender) {
        return Invalid();
      }

      raft::protocol::VoteResponse reply;
      if (auto ec = driver.ReceiveVote(now, vote, method == RpcMethod::kPreVote, reply)) {
        return ec;
      }

      if (auto ec = EncodeVoteReply(reply, packet.body)) {
        return ec;
      }
      break;
    }
    case RpcMethod::kAppendEntries: {
      DecodedAppend append;
      if (auto ec = DecodeAppend(request.body, request.attachment, append, limits)) {
        return ec;
      }

      if (sender && append.header.route.from != *sender) {
        return Invalid();
      }

      std::vector<raft::LogEntryView> views;
      if (auto ec = append.Views(views)) {
        return ec;
      }

      raft::protocol::AppendResponse reply;
      if (auto ec = driver.ReceiveAppend(now, append.header, views, reply)) {
        return ec;
      }

      if (auto ec = EncodeAppendReply(reply, packet.body)) {
        return ec;
      }
      break;
    }
    case RpcMethod::kTimeoutNow: {
      raft::protocol::TransferRequest transfer;
      if (auto ec = DecodeTransfer(request, transfer)) {
        return ec;
      }

      if (sender && transfer.route.from != *sender) {
        return Invalid();
      }

      raft::protocol::TransferResponse reply;
      if (auto ec = driver.ReceiveTransfer(now, transfer, reply)) {
        return ec;
      }

      if (auto ec = EncodeTransferReply(reply, packet)) {
        return ec;
      }
      break;
    }
    default:
      return std::make_error_code(std::errc::operation_not_supported);
  }

  response = std::move(packet);
  return {};
}

}  // namespace quorumkit::braft::detail
