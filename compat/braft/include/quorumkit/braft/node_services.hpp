#ifndef QUORUMKIT_BRAFT_NODE_SERVICES_HPP
#define QUORUMKIT_BRAFT_NODE_SERVICES_HPP

#include <system_error>

#include "quorumkit/braft/live_replica.hpp"

namespace butil {
struct EndPoint;
}

namespace quorumkit::braft {

// Register services for braft::Node before the host starts the server. Leave
// options.server, options.listen, and options.rpc_threads unset. The host
// sets the server options, then starts the listener at address.
[[nodiscard]] std::error_code AttachNodeServices(brpc::Server& server, const butil::EndPoint& address,
                                                 LiveRuntime::Options options);

}  // namespace quorumkit::braft

#endif
