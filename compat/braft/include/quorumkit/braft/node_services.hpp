#ifndef QUORUMKIT_BRAFT_NODE_SERVICES_HPP
#define QUORUMKIT_BRAFT_NODE_SERVICES_HPP

#include <system_error>

#include "quorumkit/braft/live_replica.hpp"

namespace butil {
struct EndPoint;
}

namespace quorumkit::braft {

// Register services for braft::Node before starting the server at address.
// Leave options.server, options.listen, and options.rpc_threads unset.
// Set the brpc server authenticator and options.client_authenticator.
// In options.authorize, check the authenticated user's access to the Raft
// method, group, sender and recipient, or to the requested file reader.
[[nodiscard]] std::error_code AttachNodeServices(brpc::Server& server, const butil::EndPoint& address,
                                                 LiveRuntime::Options options);

}  // namespace quorumkit::braft

#endif
