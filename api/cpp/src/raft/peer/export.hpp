#pragma once

#include "endpoint.hpp"
#include "quorumkit/raft/backup.h"

namespace quorumkit::raft::peer {

// The caller checks owner, drain and open generation before entering.
quorumkit_raft_export_result Pin(Endpoint& voter, quorumkit_raft_export* job, quorumkit_raft_log_position* cut);

}  // namespace quorumkit::raft::peer
