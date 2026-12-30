#include "quorumkit/raft/snapshot.hpp"

#include "snapshot_index.hpp"

namespace quorumkit::raft {

std::error_code CommitSnapshotInstall(LogStorage& log, LogPosition snapshot, bool keep_suffix,
                                      const SnapshotActions& actions) {
  const auto first = log.FirstIndex();
  if (first == 0 || snapshot.index < first - 1 || !detail::ValidSnapshotIndex(snapshot.index) || snapshot.term == 0 ||
      !actions.publish || !actions.load) {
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
