#include "quorumkit/raft/snapshot.hpp"

#include "snapshot_index.hpp"

namespace quorumkit::raft {

std::error_code CommitSnapshotInstall(LogStorage& log, LogPosition snapshot, bool keep_suffix,
                                      const SnapshotActions& actions, InstallProgress* progress) {
  InstallProgress ignored;
  auto& record = progress ? *progress : ignored;
  record = {};

  const auto first = log.FirstIndex();
  if (first == 0 || snapshot.index < first - 1 || !detail::ValidSnapshotIndex(snapshot.index) || snapshot.term == 0 ||
      !actions.publish || !actions.load) {
    return std::make_error_code(std::errc::invalid_argument);
  }

  using Suffix = InstallProgress::Suffix;
  using Step = InstallProgress::Step;
  record = {snapshot, first, keep_suffix ? Suffix::kKeep : Suffix::kDiscard, Step::kNone};

  if (auto ec = actions.publish()) {
    return ec;
  }
  record.through = Step::kPublished;

  if (!keep_suffix) {
    if (auto ec = log.ReplaceSuffix(first - 1, {})) {
      return ec;
    }
    record.through = Step::kTruncated;
  }

  if (auto ec = log.CompactPrefix(snapshot.index + 1)) {
    return ec;
  }
  record.through = Step::kCompacted;

  if (auto ec = actions.load()) {
    return ec;
  }
  record.through = Step::kLoadReturned;
  return {};
}

}  // namespace quorumkit::raft
