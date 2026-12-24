#include <utility>

#include "packets.hpp"
#include "quorumkit/braft/snapshot_rpc.hpp"

namespace quorumkit::braft::detail {
namespace {

std::error_code Invalid() { return std::make_error_code(std::errc::invalid_argument); }

}  // namespace

std::error_code EncodeSnapshotReply(const protocol::SnapshotResponse& response, RpcPacket& packet) {
  return EncodeInstallResponse({.term = static_cast<int64_t>(response.term), .success = response.success}, packet);
}

std::error_code DecodeSnapshotReply(const RpcPacket& packet, protocol::SnapshotResponse& response) {
  InstallSnapshotResponse reply;
  if (auto ec = DecodeInstallResponse(packet, reply)) {
    return ec;
  }

  response = {.term = static_cast<uint64_t>(reply.term), .success = reply.success};
  return {};
}

std::error_code EncodePacket(const quorumkit::OutboundRequest& out, RpcMethod& method, RpcPacket& packet) {
  switch (out.token.kind) {
    case RequestKind::kPreVote:
    case RequestKind::kVote:
      method = out.token.kind == RequestKind::kPreVote ? RpcMethod::kPreVote : RpcMethod::kRequestVote;
      return EncodeVote(std::get<protocol::VoteRequest>(out.request), packet.body);
    case RequestKind::kAppend:
      method = RpcMethod::kAppendEntries;
      return EncodeAppend(std::get<protocol::AppendRequest>(out.request), packet.body, packet.attachment);
    case RequestKind::kTransfer:
      method = RpcMethod::kTimeoutNow;
      return EncodeTransfer(std::get<protocol::TransferRequest>(out.request), packet);
    case RequestKind::kSnapshot:
      return std::make_error_code(std::errc::operation_not_supported);
  }

  return Invalid();
}

std::error_code DecodeReply(RequestKind kind, const RpcPacket& packet, Reply& reply) {
  if (kind != RequestKind::kSnapshot && !packet.attachment.empty()) {
    return std::make_error_code(std::errc::bad_message);
  }

  switch (kind) {
    case RequestKind::kPreVote:
    case RequestKind::kVote:
      return DecodeVoteReply(packet.body, reply.emplace<protocol::VoteResponse>());
    case RequestKind::kAppend:
      return DecodeAppendReply(packet.body, reply.emplace<protocol::AppendResponse>());
    case RequestKind::kSnapshot:
      return DecodeSnapshotReply(packet, reply.emplace<protocol::SnapshotResponse>());
    case RequestKind::kTransfer:
      return DecodeTransferReply(packet, reply.emplace<protocol::TransferResponse>());
  }

  return Invalid();
}

std::error_code ReceivePacket(quorumkit::Driver& driver, TimeMs now, RpcMethod method, const RpcPacket& request,
                              RpcPacket& response, AppendEntriesLimits limits, std::optional<std::string_view> sender) {
  if (method != RpcMethod::kAppendEntries && !request.attachment.empty()) {
    return Invalid();
  }

  RpcPacket packet;
  switch (method) {
    case RpcMethod::kPreVote:
    case RpcMethod::kRequestVote: {
      protocol::VoteRequest vote;
      if (auto ec = DecodeVote(request.body, vote)) {
        return ec;
      }

      if (sender && vote.route.from != *sender) {
        return Invalid();
      }

      protocol::VoteResponse reply;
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

      std::vector<LogEntryView> views;
      if (auto ec = append.Views(views)) {
        return ec;
      }

      protocol::AppendResponse reply;
      if (auto ec = driver.ReceiveAppend(now, append.header, views, reply)) {
        return ec;
      }

      if (auto ec = EncodeAppendReply(reply, packet.body)) {
        return ec;
      }
      break;
    }
    case RpcMethod::kTimeoutNow: {
      protocol::TransferRequest transfer;
      if (auto ec = DecodeTransfer(request, transfer)) {
        return ec;
      }

      if (sender && transfer.route.from != *sender) {
        return Invalid();
      }

      protocol::TransferResponse reply;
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
