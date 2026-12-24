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
  // Publication may finish before a directory sync fails.
  bool published = false;
};

using CaptureSnapshot = std::function<SnapshotPublication(const SnapshotMetadata&)>;

// Execute a snapshot install after Replica::InstallSnapshot has accepted it.
// Call on the replica thread. Stop the replica on error and recover from disk
// before using it again. Publication may have finished even if a later step fails.
[[nodiscard]] std::error_code CommitSnapshotInstall(LogStorage& log, LogPosition snapshot, bool keep_suffix,
                                                    const SnapshotActions& actions);

}  // namespace quorumkit::raft

#endif
