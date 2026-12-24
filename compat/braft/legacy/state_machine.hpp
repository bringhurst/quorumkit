#ifndef QUORUMKIT_BRAFT_LEGACY_STATE_MACHINE_HPP
#define QUORUMKIT_BRAFT_LEGACY_STATE_MACHINE_HPP

#include <braft/raft.h>

#include "quorumkit/raft/types.hpp"

namespace quorumkit::braft::legacy {

struct ApplyResult {
  butil::Status status;
  bool gave_closure_to_application = false;
};

// Call on the replica worker. The application follows the braft closure
// ownership rules. Pass no closure when applying a remote or replayed entry.
// A failed apply stops the replica. This helper does not undo application work.
[[nodiscard]] ApplyResult ApplyOne(::braft::StateMachine& machine, raft::LogPosition position, const butil::IOBuf& data,
                                   ::braft::Closure* done = nullptr);

}  // namespace quorumkit::braft::legacy

#endif
