#ifndef QUORUMKIT_BRAFT_SNAPSHOT_BACKEND_HPP
#define QUORUMKIT_BRAFT_SNAPSHOT_BACKEND_HPP

#include <optional>

#include "quorumkit/braft/snapshot_rpc.hpp"
#include "quorumkit/raft/snapshot.hpp"

namespace quorumkit::braft {

// Own the published images for one replica. The driver calls these methods
// on its worker. Keep the image store separate from the download directory.
// The backend owns its files and lock through the last exported reader.
class SnapshotBackend {
 public:
  virtual ~SnapshotBackend() = default;

  // Return the latest durable image or no metadata for an empty store.
  // This runs during open before the driver uses the log.
  [[nodiscard]] virtual std::error_code Find(std::optional<raft::SnapshotMetadata>& latest) = 0;
  [[nodiscard]] virtual std::error_code Load(const raft::SnapshotMetadata& expected) = 0;

  // Capture at the driver's applied index. Report whether an image may be
  // visible if the save fails after publication started.
  [[nodiscard]] virtual raft::SnapshotPublication Capture(const raft::SnapshotMetadata& expected) = 0;

  // Sync and publish the verified download in the backend. The stage is
  // borrowed for the call and will be removed by the download owner. Load
  // runs after the driver has reconciled the log to the published image.
  [[nodiscard]] virtual std::error_code Publish(const StagedSnapshot& stage) = 0;

  // Offer this exact position and voter list. The reader owns the image
  // until the install RPC releases it, which can happen on another thread.
  [[nodiscard]] virtual std::error_code Export(const raft::SnapshotMetadata& expected, SnapshotExport& offer) = 0;
};

}  // namespace quorumkit::braft

#endif
