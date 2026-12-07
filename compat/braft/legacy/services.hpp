#ifndef QUORUMKIT_BRAFT_LEGACY_SERVICES_HPP
#define QUORUMKIT_BRAFT_LEGACY_SERVICES_HPP

#include <butil/endpoint.h>

#include "quorumkit/braft/live_replica.hpp"

namespace quorumkit::braft::legacy {

// Find the runtime created by braft::add_service. The caller starts the
// listener before opening replicas and stops the replicas before destroying it.
[[nodiscard]] std::shared_ptr<LiveRuntime> FindRuntime(butil::EndPoint address);

}  // namespace quorumkit::braft::legacy

#endif
