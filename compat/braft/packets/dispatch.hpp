#ifndef QUORUMKIT_BRAFT_DISPATCH_HPP
#define QUORUMKIT_BRAFT_DISPATCH_HPP

#include "quorumkit/braft/append_entries.hpp"
#include "quorumkit/braft/message.hpp"
#include "quorumkit/raft/driver.hpp"

namespace quorumkit::braft::detail {

// The transport owns snapshot delivery. Share the other RPCs across transports.
[[nodiscard]] std::error_code EncodePacket(const raft::OutboundRequest& out, RpcMethod& method, RpcPacket& packet);

// Packet transports can pass the authenticated sender for a check before dispatch.
[[nodiscard]] std::error_code ReceivePacket(raft::Driver& driver, raft::TimeMs now, RpcMethod method,
                                            const RpcPacket& request, RpcPacket& response, AppendEntriesLimits limits,
                                            std::optional<std::string_view> sender = {});
[[nodiscard]] std::error_code DecodeReply(raft::RequestKind kind, const RpcPacket& packet, raft::Reply& reply);

[[nodiscard]] std::error_code EncodeSnapshotReply(const raft::protocol::SnapshotResponse& response, RpcPacket& packet);

}  // namespace quorumkit::braft::detail

#endif
