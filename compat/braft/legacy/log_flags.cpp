#include "log_flags.hpp"

namespace braft {

DEFINE_int32(raft_max_segment_size, 8 * 1024 * 1024, "Raft log segment rotation threshold in bytes");
DEFINE_int32(raft_max_entries_size, 1024, "Maximum entries in each AppendEntries request");
DEFINE_int32(raft_max_body_size, 512 * 1024, "AppendEntries attachment size target in bytes");

}  // namespace braft
