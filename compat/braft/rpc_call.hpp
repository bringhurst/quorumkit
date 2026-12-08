#ifndef QUORUMKIT_BRAFT_RPC_CALL_HPP
#define QUORUMKIT_BRAFT_RPC_CALL_HPP

#include <brpc/controller.h>

#include <optional>
#include <stop_token>

#include "quorumkit/braft/rpc.hpp"

namespace quorumkit::braft::detail {

// A bad request can complete inline without using a channel.
[[nodiscard]] std::optional<brpc::CallId> StartRpc(brpc::Channel& channel, RpcMethod method, const RpcPacket& request,
                                                   RpcReply reply, int timeout_ms = 0);

// Wait for the reply and release the call's messages before returning.
[[nodiscard]] std::error_code CallRpc(brpc::Channel& channel, RpcMethod method, const RpcPacket& request,
                                      RpcPacket& response, std::stop_token stop = {}, int timeout_ms = 0);

}  // namespace quorumkit::braft::detail

#endif
