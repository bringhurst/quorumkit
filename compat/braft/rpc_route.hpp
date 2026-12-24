#ifndef QUORUMKIT_BRAFT_RPC_ROUTE_HPP
#define QUORUMKIT_BRAFT_RPC_ROUTE_HPP

#include "quorumkit/braft/rpc_endpoint.hpp"

namespace quorumkit::braft::detail {

struct ReplicaRoute {
  RpcDispatch dispatch;
  RpcEndpoint::LookupLeader leader;
  bool accept_cli;
  AppendEntriesLimits append_limits;
};

// Authorize the request and keep the same route through dispatch. A replica
// can unregister and reopen with different limits while the call runs.
using ResolveRoute = std::function<std::error_code(RpcMethod, const RpcAddress&, std::shared_ptr<const ReplicaRoute>&)>;

[[nodiscard]] std::unique_ptr<google::protobuf::Service> MakeRoutedRaftRpcService(ResolveRoute resolve);

}  // namespace quorumkit::braft::detail

#endif
