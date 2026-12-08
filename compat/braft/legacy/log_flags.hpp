#ifndef QUORUMKIT_BRAFT_LEGACY_LOG_FLAGS_HPP
#define QUORUMKIT_BRAFT_LEGACY_LOG_FLAGS_HPP

#include <gflags/gflags.h>

namespace braft {

DECLARE_bool(raft_create_parent_directories);
DECLARE_int32(raft_max_segment_size);
DECLARE_int32(raft_max_entries_size);
DECLARE_int32(raft_max_parallel_append_entries_rpc_num);
DECLARE_int32(raft_max_body_size);

}  // namespace braft

#endif
