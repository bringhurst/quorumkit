#include "quorumkit/braft/cli_client.hpp"

#include <future>
#include <memory>
#include <utility>

#include "cli.pb.h"
#include "peer_lists.hpp"
#include "quorumkit/braft/rpc.hpp"

namespace quorumkit::braft {
namespace {

namespace wire = compat::wire;

std::error_code Invalid() { return std::make_error_code(std::errc::invalid_argument); }

std::error_code Call(brpc::Channel& channel, const std::string& group, const std::string& peer, RpcMethod method,
                     const google::protobuf::Message& message, wire::GetLeaderResponse* leader = nullptr) {
  if (!detail::ValidId(group) || !detail::ValidId(peer)) {
    return Invalid();
  }

  RpcPacket packet;
  if (!message.SerializeToString(&packet.body)) {
    return Invalid();
  }

  using Result = std::pair<std::error_code, RpcPacket>;
  auto done = std::make_shared<std::promise<Result>>();
  auto completed = done->get_future();
  SendRpc(channel, method, std::move(packet),
          [done](auto error, auto reply) { done->set_value({error, std::move(reply)}); });
  auto [error, reply] = completed.get();
  if (error) {
    return error;
  }

  if (!reply.attachment.empty() || (leader && !leader->ParseFromString(reply.body))) {
    return std::make_error_code(std::errc::protocol_error);
  }

  return {};
}

bool SetNewPeers(std::span<const std::string> voters, auto& request) {
  if (voters.empty()) {
    return false;
  }

  for (const auto& voter : voters) {
    if (!detail::ValidId(voter)) {
      return false;
    }

    request.add_new_peers(voter);
  }

  return true;
}

std::error_code EditVoter(brpc::Channel& channel, const std::string& group, const std::string& leader,
                          std::string_view voter, RpcMethod method) {
  if (!detail::ValidId(voter)) {
    return Invalid();
  }

  wire::PeerChangeRequest request;
  request.set_group_id(group);
  request.set_leader_id(leader);
  request.set_peer_id(voter.data(), voter.size());
  return Call(channel, group, leader, method, request);
}

}  // namespace

CliClient::CliClient(brpc::Channel& channel, std::string_view group, std::string_view peer)
    : channel_(channel), group_(group), peer_(peer) {}

std::error_code CliClient::GetLeader(std::string& leader) const {
  wire::GetLeaderRequest request;
  request.set_group_id(group_);
  request.set_peer_id(peer_);
  wire::GetLeaderResponse response;
  if (auto error = Call(channel_, group_, peer_, RpcMethod::kGetLeader, request, &response)) {
    return error;
  }

  if (!detail::ValidId(response.leader_id())) {
    return std::make_error_code(std::errc::protocol_error);
  }

  leader = std::move(*response.mutable_leader_id());
  return {};
}

std::error_code CliClient::CaptureSnapshot() const {
  wire::SnapshotRequest request;
  request.set_group_id(group_);
  request.set_peer_id(peer_);
  return Call(channel_, group_, peer_, RpcMethod::kCaptureSnapshot, request);
}

std::error_code CliClient::TransferLeadership(std::optional<std::string_view> target) const {
  wire::TransferLeaderRequest request;
  request.set_group_id(group_);
  request.set_leader_id(peer_);
  if (target) {
    if (!detail::ValidId(*target)) {
      return Invalid();
    }

    request.set_peer_id(target->data(), target->size());
  }

  return Call(channel_, group_, peer_, RpcMethod::kTransferLeader, request);
}

std::error_code CliClient::AddVoter(std::string_view voter) const {
  return EditVoter(channel_, group_, peer_, voter, RpcMethod::kAddPeer);
}

std::error_code CliClient::RemoveVoter(std::string_view voter) const {
  return EditVoter(channel_, group_, peer_, voter, RpcMethod::kRemovePeer);
}

std::error_code CliClient::ChangeVoters(std::span<const std::string> voters) const {
  wire::ChangePeersRequest request;
  request.set_group_id(group_);
  request.set_leader_id(peer_);
  if (!SetNewPeers(voters, request)) {
    return Invalid();
  }

  return Call(channel_, group_, peer_, RpcMethod::kChangePeers, request);
}

std::error_code CliClient::ResetVoters(std::span<const std::string> voters) const {
  wire::ResetPeerRequest request;
  request.set_group_id(group_);
  request.set_peer_id(peer_);
  if (!SetNewPeers(voters, request)) {
    return Invalid();
  }

  return Call(channel_, group_, peer_, RpcMethod::kResetPeer, request);
}

}  // namespace quorumkit::braft
