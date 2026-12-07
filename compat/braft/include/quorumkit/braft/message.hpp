#ifndef QUORUMKIT_BRAFT_MESSAGE_HPP
#define QUORUMKIT_BRAFT_MESSAGE_HPP

#include <string>
#include <system_error>

namespace quorumkit::braft {

class FollowerReceiver;

enum class RpcMethod {
  kPreVote,
  kRequestVote,
  kAppendEntries,
  kInstallSnapshot,
  kTimeoutNow,
  kGetFile,
  kGetLeader,
  kCaptureSnapshot,
  kTransferLeader,
  kAddPeer,
  kRemovePeer,
  kChangePeers,
  kResetPeer,
};

struct RpcPacket {
  std::string body;
  std::string attachment;
};

// Run on the replica's thread. A vote grant or leader contact can reset the
// election timer. A stale append never resets it.
[[nodiscard]] std::error_code HandleFollowerRpc(FollowerReceiver& replica, RpcMethod method, const RpcPacket& request,
                                                RpcPacket& response, bool* reset_election = nullptr);

}  // namespace quorumkit::braft

#endif
