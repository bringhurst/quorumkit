#ifndef QUORUMKIT_BRAFT_ENTRY_KIND_HPP
#define QUORUMKIT_BRAFT_ENTRY_KIND_HPP

#include <exception>

#include "quorumkit/braft/log_record.hpp"
#include "quorumkit/raft/log_storage.hpp"

namespace quorumkit::braft::detail {

[[nodiscard]] inline raft::EntryKind ToEntryKind(EntryType type) {
  switch (type) {
    case EntryType::kNoOp:
      return raft::EntryKind::kNoOp;
    case EntryType::kData:
      return raft::EntryKind::kData;
    case EntryType::kConfiguration:
      return raft::EntryKind::kConfiguration;
  }

  std::terminate();
}

[[nodiscard]] inline EntryType ToEntryType(raft::EntryKind kind) {
  switch (kind) {
    case raft::EntryKind::kNoOp:
      return EntryType::kNoOp;
    case raft::EntryKind::kData:
      return EntryType::kData;
    case raft::EntryKind::kConfiguration:
      return EntryType::kConfiguration;
  }

  std::terminate();
}

}  // namespace quorumkit::braft::detail

#endif
