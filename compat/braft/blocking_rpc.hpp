#ifndef QUORUMKIT_BRAFT_BLOCKING_RPC_HPP
#define QUORUMKIT_BRAFT_BLOCKING_RPC_HPP

#include <stop_token>

#include "quorumkit/braft/rpc.hpp"

namespace quorumkit::braft::detail {

// Wait for the reply and release the call's messages before returning.
[[nodiscard]] std::error_code CallRpc(brpc::Channel& channel, RpcMethod method, const RpcPacket& request,
                                      RpcPacket& response, std::stop_token stop = {});

}  // namespace quorumkit::braft::detail

#endif
