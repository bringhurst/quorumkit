#include <braft/cli.h>
#include <brpc/channel.h>
#include <butil/errno.h>

#include <cerrno>
#include <future>
#include <utility>

#include "cli.pb.h"
#include "quorumkit/braft/rpc.hpp"

namespace braft::cli {
namespace {

namespace compat = quorumkit::braft;
namespace wire = quorumkit::compat::wire;
using compat::RpcMethod;

butil::Status Call(const PeerId& peer, const CliOptions& options, RpcMethod method,
                   const google::protobuf::Message& message, compat::RpcPacket* response = nullptr) {
  if (peer.is_empty() || options.timeout_ms < -1 || options.max_retry < -1) {
    return {EINVAL, "Invalid CLI destination or options"};
  }

  compat::RpcPacket packet;
  if (!message.SerializeToString(&packet.body)) {
    return {EINVAL, "Invalid CLI request"};
  }

  brpc::ChannelOptions settings;
  settings.protocol = "baidu_std";
  settings.timeout_ms = options.timeout_ms;
  settings.max_retry = options.max_retry;
  brpc::Channel channel;
  if (channel.Init(peer.addr, &settings) != 0) {
    return {EHOSTUNREACH, "Cannot open CLI channel to %s", peer.to_string().c_str()};
  }

  using Result = std::pair<std::error_code, compat::RpcPacket>;
  auto done = std::make_shared<std::promise<Result>>();
  auto completed = done->get_future();
  compat::SendRpc(channel, method, std::move(packet),
                  [done](auto error, auto reply) { done->set_value({error, std::move(reply)}); });
  auto [error, reply] = completed.get();
  if (error) {
    return {error.value(), "CLI call to %s: %s", peer.to_string().c_str(), berror(error.value())};
  }

  if (response) {
    *response = std::move(reply);
  }

  return {};
}

struct Leader {
  PeerId peer;
  std::string id;
};

butil::Status FindLeader(const GroupId& group, const Configuration& voters, const CliOptions& options, Leader& leader) {
  if (group.empty() || voters.empty()) {
    return {EINVAL, "Empty group or voter list"};
  }

  butil::Status status;
  for (const auto& peer : voters) {
    wire::GetLeaderRequest message;
    message.set_group_id(group);
    message.set_peer_id(peer.to_string());
    compat::RpcPacket response;
    status = Call(peer, options, RpcMethod::kGetLeader, message, &response);
    if (!status.ok()) {
      continue;
    }

    wire::GetLeaderResponse result;
    if (!result.ParseFromString(response.body) || leader.peer.parse(result.leader_id()) != 0 ||
        leader.peer.is_empty()) {
      status.set_error(EPROTO, "Invalid CLI leader reply from %s", peer.to_string().c_str());
      continue;
    }

    leader.id = result.leader_id();
    return {};
  }

  return status;
}

butil::Status EditPeer(const GroupId& group, const Configuration& voters, const PeerId& peer, const CliOptions& options,
                       RpcMethod method) {
  if (peer.is_empty()) {
    return {EINVAL, "Empty peer for voter edit"};
  }

  Leader leader;
  if (auto status = FindLeader(group, voters, options, leader); !status.ok()) {
    return status;
  }

  wire::PeerChangeRequest message;
  message.set_group_id(group);
  message.set_leader_id(leader.id);
  message.set_peer_id(peer.to_string());
  return Call(leader.peer, options, method, message);
}

}  // namespace

butil::Status add_peer(const GroupId& group, const Configuration& voters, const PeerId& peer,
                       const CliOptions& options) {
  return EditPeer(group, voters, peer, options, RpcMethod::kAddPeer);
}

butil::Status remove_peer(const GroupId& group, const Configuration& voters, const PeerId& peer,
                          const CliOptions& options) {
  return EditPeer(group, voters, peer, options, RpcMethod::kRemovePeer);
}

butil::Status change_peers(const GroupId& group, const Configuration& voters, const Configuration& replacement,
                           const CliOptions& options) {
  if (replacement.empty()) {
    return {EINVAL, "Empty replacement voter list"};
  }

  Leader leader;
  if (auto status = FindLeader(group, voters, options, leader); !status.ok()) {
    return status;
  }

  wire::ChangePeersRequest message;
  message.set_group_id(group);
  message.set_leader_id(leader.id);
  for (const auto& peer : replacement) {
    message.add_new_peers(peer.to_string());
  }

  return Call(leader.peer, options, RpcMethod::kChangePeers, message);
}

butil::Status transfer_leader(const GroupId& group, const Configuration& voters, const PeerId& target,
                              const CliOptions& options) {
  Leader leader;
  if (auto status = FindLeader(group, voters, options, leader); !status.ok()) {
    return status;
  }

  if (leader.peer == target) {
    return {};
  }

  wire::TransferLeaderRequest message;
  message.set_group_id(group);
  message.set_leader_id(leader.id);
  if (!target.is_empty()) {
    message.set_peer_id(target.to_string());
  }

  return Call(leader.peer, options, RpcMethod::kTransferLeader, message);
}

butil::Status reset_peer(const GroupId&, const PeerId&, const Configuration&, const CliOptions&) {
  return {ENOTSUP, "Forced voter reset is not supported"};
}

butil::Status snapshot(const GroupId& group, const PeerId& peer, const CliOptions& options) {
  if (group.empty()) {
    return {EINVAL, "Empty group"};
  }

  wire::SnapshotRequest message;
  message.set_group_id(group);
  message.set_peer_id(peer.to_string());
  return Call(peer, options, RpcMethod::kCaptureSnapshot, message);
}

}  // namespace braft::cli
