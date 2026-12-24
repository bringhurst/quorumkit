#ifndef QUORUMKIT_BRAFT_ENTRY_KIND_HPP
#define QUORUMKIT_BRAFT_ENTRY_KIND_HPP

#include <exception>

#include "quorumkit/braft/log_record.hpp"
#include "quorumkit/log_storage.hpp"

namespace quorumkit::braft::detail {

[[nodiscard]] inline EntryKind ToEntryKind(EntryType type) {
  switch (type) {
    case EntryType::kNoOp:
      return EntryKind::kNoOp;
    case EntryType::kData:
      return EntryKind::kData;
    case EntryType::kConfiguration:
      return EntryKind::kConfiguration;
  }

  std::terminate();
}

[[nodiscard]] inline EntryType ToEntryType(EntryKind kind) {
  switch (kind) {
    case EntryKind::kNoOp:
      return EntryType::kNoOp;
    case EntryKind::kData:
      return EntryType::kData;
    case EntryKind::kConfiguration:
      return EntryType::kConfiguration;
  }

  std::terminate();
}

}  // namespace quorumkit::braft::detail

#endif
