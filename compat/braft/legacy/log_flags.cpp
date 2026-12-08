#include "log_flags.hpp"

namespace braft {

DEFINE_bool(raft_create_parent_directories, true, "Create parent directories for new log stores");
DEFINE_int32(raft_max_segment_size, 8 * 1024 * 1024, "Raft log segment rotation threshold in bytes");
DEFINE_int32(raft_max_entries_size, 1024, "Maximum entries in outstanding AppendEntries requests per follower");
DEFINE_int32(raft_max_parallel_append_entries_rpc_num, 1,
             "Maximum outstanding data AppendEntries requests per follower");
DEFINE_int32(raft_max_body_size, 512 * 1024, "AppendEntries attachment size target in bytes");

}  // namespace braft
