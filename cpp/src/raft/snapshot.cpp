#include "quorumkit/raft/snapshot.hpp"

#include <limits>

namespace quorumkit::raft {

std::error_code CommitSnapshotInstall(LogStorage& log, LogPosition snapshot, bool keep_suffix,
                                      const SnapshotActions& actions) {
  const auto first = log.FirstIndex();
  if (first == 0 || snapshot.index < first - 1 || snapshot.index == 0 ||
      snapshot.index == std::numeric_limits<uint64_t>::max() || snapshot.term == 0 || !actions.publish ||
      !actions.load) {
    return std::make_error_code(std::errc::invalid_argument);
  }

  if (auto ec = actions.publish()) {
    return ec;
  }

  if (!keep_suffix) {
    if (auto ec = log.ReplaceSuffix(first - 1, {})) {
      return ec;
    }
  }

  if (auto ec = log.CompactPrefix(snapshot.index + 1)) {
    return ec;
  }

  return actions.load();
}

}  // namespace quorumkit::raft
