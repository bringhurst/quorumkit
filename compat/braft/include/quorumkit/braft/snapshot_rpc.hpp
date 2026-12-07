#ifndef QUORUMKIT_BRAFT_SNAPSHOT_RPC_HPP
#define QUORUMKIT_BRAFT_SNAPSHOT_RPC_HPP

#include "quorumkit/braft/message.hpp"
#include "quorumkit/braft/snapshot_download.hpp"

namespace quorumkit::braft {

struct InstallSnapshotRequest {
  std::string group_id;
  std::string server_id;
  std::string peer_id;
  int64_t term;
  SnapshotManifest snapshot;
  std::string uri;
};

struct InstallSnapshotResponse {
  int64_t term;
  bool success;
};

[[nodiscard]] std::error_code DecodeInstallSnapshot(const RpcPacket& packet, InstallSnapshotRequest& request);
[[nodiscard]] std::error_code EncodeInstallSnapshot(const InstallSnapshotRequest& request, RpcPacket& packet);
[[nodiscard]] std::error_code DecodeInstallResponse(const RpcPacket& packet, InstallSnapshotResponse& response);
[[nodiscard]] std::error_code EncodeInstallResponse(const InstallSnapshotResponse& response, RpcPacket& packet);

struct SnapshotDownloadTask {
  uint64_t id;
  RemoteSnapshotReader reader;
  SnapshotManifest expected;
  std::filesystem::path storage;
};

}  // namespace quorumkit::braft

#endif
