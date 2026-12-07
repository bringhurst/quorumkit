#ifndef QUORUMKIT_BRAFT_RPC_HPP
#define QUORUMKIT_BRAFT_RPC_HPP

#include <google/protobuf/service.h>

#include <functional>
#include <memory>
#include <string>
#include <system_error>

namespace brpc {
class Channel;
}

namespace quorumkit::braft {

class FollowerReceiver;

enum class RpcMethod { kPreVote, kRequestVote, kAppendEntries, kInstallSnapshot, kTimeoutNow, kGetFile };

struct RpcPacket {
  std::string body;
  std::string attachment;
};

using RpcReply = std::function<void(std::error_code, RpcPacket)>;
using RpcDispatch = std::function<void(RpcMethod, RpcPacket, RpcReply)>;

// Register the result with brpc::Server. Dispatch can run concurrently on
// brpc workers. It can move the packet and reply to the replica's queue.
// Call the reply once, after processing. Dropping it cancels the call.
[[nodiscard]] std::unique_ptr<google::protobuf::Service> MakeRaftRpcService(RpcDispatch dispatch);
[[nodiscard]] std::unique_ptr<google::protobuf::Service> MakeFileRpcService(RpcDispatch dispatch);

// Send through a channel configured for baidu_std. The reply can run inline
// when the request is invalid. The caller keeps the channel and its reply
// context alive until completion.
void SendRpc(brpc::Channel& channel, RpcMethod method, RpcPacket request, RpcReply reply);

// Run on the follower's thread. Snapshot install and transfer need their own
// handlers. Transport errors do not become Raft replies.
[[nodiscard]] std::error_code HandleFollowerRpc(FollowerReceiver& follower, RpcMethod method, const RpcPacket& request,
                                                RpcPacket& response);

}  // namespace quorumkit::braft

#endif
