#ifndef QUORUMKIT_BRAFT_LEGACY_SNAPSHOT_THROTTLE_HPP
#define QUORUMKIT_BRAFT_LEGACY_SNAPSHOT_THROTTLE_HPP

#include <braft/snapshot_throttle.h>

#include "quorumkit/braft/live_replica.hpp"

namespace quorumkit::braft::legacy {

[[nodiscard]] std::shared_ptr<const SnapshotRateLimit> MakeSnapshotRateLimit(
    const scoped_refptr<::braft::SnapshotThrottle>& throttle);

void SetSnapshotThrottle(const scoped_refptr<::braft::SnapshotThrottle>& throttle, LiveReplica::Options& options);

}  // namespace quorumkit::braft::legacy

#endif
