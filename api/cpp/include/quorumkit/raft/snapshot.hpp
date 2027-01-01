#ifndef QUORUMKIT_RAFT_SNAPSHOT_HPP
#define QUORUMKIT_RAFT_SNAPSHOT_HPP

#include <functional>
#include <system_error>

#include "quorumkit/raft/log_storage.hpp"

namespace quorumkit::raft {

struct SnapshotActions {
  // Sync and publish the staged snapshot before returning success.
  std::function<std::error_code()> publish;

  // Load the application state from the published snapshot.
  std::function<std::error_code()> load;
};

struct StagedInstall {
  // Check the staged data against the request before changing the replica.
  std::function<std::error_code(const SnapshotMetadata&)> verify;
  SnapshotActions actions;
};

struct SnapshotPublication {
  std::error_code error;
  // On error set this if the new name might have reached disk. Both a
  // rename I/O error and a failed parent sync require a fresh open.
  bool published = false;
};

using CaptureSnapshot = std::function<SnapshotPublication(const SnapshotMetadata&)>;

// What finished before the first install error? The suffix decision
// comes from Raft. A step counts only after its callback succeeds.
// A failed publication can leave either image on disk. Ask the writer
// which failure it saw before trying a fresh open.
struct InstallProgress {
  enum class Suffix { kUndecided, kKeep, kDiscard };
  enum class Step { kNone, kPublished, kTruncated, kCompacted, kLoadReturned };

  LogPosition cut{};
  uint64_t first_index = 0;  // First visible position before the edit.
  Suffix suffix = Suffix::kUndecided;
  Step through = Step::kNone;
};

// Execute a snapshot install after Replica::InstallSnapshot has accepted it.
// Call on the replica thread. Stop the replica on error and recover from disk
// before using it again. Publication may have finished even if a later step fails.
[[nodiscard]] std::error_code CommitSnapshotInstall(LogStorage& log, LogPosition snapshot, bool keep_suffix,
                                                    const SnapshotActions& actions,
                                                    InstallProgress* progress = nullptr);

}  // namespace quorumkit::raft

#endif
