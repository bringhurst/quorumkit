#include "quorumkit/braft/snapshot_rpc.hpp"

#include <limits>
#include <utility>

#include "peer_lists.hpp"
#include "snapshot_transfer.pb.h"

namespace quorumkit::braft {
namespace {

namespace wire = compat::wire;

constexpr std::size_t kMaxReplyBytes = 4096;

std::error_code Invalid() { return std::make_error_code(std::errc::invalid_argument); }

bool ValidRequest(const InstallSnapshotRequest& request) {
  const auto& snapshot = request.snapshot;
  return detail::ValidId(request.group_id) && detail::ValidId(request.server_id) && detail::ValidId(request.peer_id) &&
         detail::ValidId(request.uri) && snapshot.index > 0 && snapshot.index < std::numeric_limits<int64_t>::max() &&
         snapshot.term > 0 && snapshot.term <= request.term && !snapshot.peers.empty() &&
         detail::ValidPeers(snapshot.peers) && detail::ValidPeers(snapshot.old_peers);
}

template <typename Message>
std::error_code EncodePacket(const Message& message, std::size_t limit, RpcPacket& packet) {
  if (message.ByteSizeLong() > limit) {
    return std::make_error_code(std::errc::message_size);
  }

  RpcPacket encoded;
  if (!message.SerializeToString(&encoded.body)) {
    return std::make_error_code(std::errc::io_error);
  }

  packet = std::move(encoded);
  return {};
}

}  // namespace

std::error_code DecodeInstallSnapshot(const RpcPacket& packet, InstallSnapshotRequest& request) {
  wire::InstallSnapshotRequest message;
  if (!packet.attachment.empty() || packet.body.size() > kMaxSnapshotManifestBytes ||
      !message.ParseFromString(packet.body)) {
    return Invalid();
  }

  const auto& meta = message.meta();
  InstallSnapshotRequest decoded{.group_id = message.group_id(),
                                 .server_id = message.server_id(),
                                 .peer_id = message.peer_id(),
                                 .term = message.term(),
                                 .snapshot = {.index = meta.last_included_index(),
                                              .term = meta.last_included_term(),
                                              .peers = {meta.peers().begin(), meta.peers().end()},
                                              .old_peers = {meta.old_peers().begin(), meta.old_peers().end()},
                                              .files = {}},
                                 .uri = message.uri()};
  if (!ValidRequest(decoded)) {
    return Invalid();
  }

  request = std::move(decoded);
  return {};
}

std::error_code EncodeInstallSnapshot(const InstallSnapshotRequest& request, RpcPacket& packet) {
  if (!ValidRequest(request)) {
    return Invalid();
  }

  wire::InstallSnapshotRequest message;
  message.set_group_id(request.group_id);
  message.set_server_id(request.server_id);
  message.set_peer_id(request.peer_id);
  message.set_term(request.term);
  message.set_uri(request.uri);
  auto* meta = message.mutable_meta();
  meta->set_last_included_index(request.snapshot.index);
  meta->set_last_included_term(request.snapshot.term);
  for (const auto& peer : request.snapshot.peers) {
    meta->add_peers(peer);
  }

  for (const auto& peer : request.snapshot.old_peers) {
    meta->add_old_peers(peer);
  }

  return EncodePacket(message, kMaxSnapshotManifestBytes, packet);
}

std::error_code DecodeInstallResponse(const RpcPacket& packet, InstallSnapshotResponse& response) {
  wire::InstallSnapshotResponse message;
  if (!packet.attachment.empty() || packet.body.size() > kMaxReplyBytes || !message.ParseFromString(packet.body) ||
      message.term() < 0) {
    return Invalid();
  }

  response = {.term = message.term(), .success = message.success()};
  return {};
}

std::error_code EncodeInstallResponse(const InstallSnapshotResponse& response, RpcPacket& packet) {
  if (response.term < 0) {
    return Invalid();
  }

  wire::InstallSnapshotResponse message;
  message.set_term(response.term);
  message.set_success(response.success);
  return EncodePacket(message, kMaxReplyBytes, packet);
}

}  // namespace quorumkit::braft
