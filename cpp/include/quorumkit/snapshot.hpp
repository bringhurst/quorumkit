#ifndef QUORUMKIT_SNAPSHOT_HPP
#define QUORUMKIT_SNAPSHOT_HPP

#include <functional>
#include <system_error>

#include "quorumkit/log_storage.hpp"

namespace quorumkit {

struct SnapshotActions {
  // Sync and publish the staged snapshot before returning success.
  std::function<std::error_code()> publish;

  // Load the application state from the published snapshot.
  std::function<std::error_code()> load;
};

// Execute a snapshot install after Replica::InstallSnapshot has accepted it.
// Call on the replica thread. Stop the replica on error and recover from disk
// before using it again. Publication may have finished even if a later step fails.
[[nodiscard]] std::error_code CommitSnapshotInstall(LogStorage& log, LogPosition snapshot, bool keep_suffix,
                                                    const SnapshotActions& actions);

}  // namespace quorumkit

#endif
