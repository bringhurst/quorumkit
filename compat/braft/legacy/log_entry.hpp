#ifndef QUORUMKIT_BRAFT_LEGACY_LOG_ENTRY_HPP
#define QUORUMKIT_BRAFT_LEGACY_LOG_ENTRY_HPP

#include <braft/log_entry.h>

#include "quorumkit/braft/segment_log.hpp"

namespace quorumkit::braft::legacy {

int DecodeEntry(const StoredLogRecord& record, int64_t index, scoped_refptr<::braft::LogEntry>& entry);

}  // namespace quorumkit::braft::legacy

#endif
