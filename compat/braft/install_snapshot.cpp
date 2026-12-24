#include <fcntl.h>
#include <sys/stat.h>

#include <utility>

#include "storage/file.hpp"
#include "packets.hpp"
#include "peer_endpoint.hpp"
#include "replica_state.hpp"

namespace quorumkit::braft {
namespace {

constexpr int kReadDirectory = O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW;

std::error_code Invalid() { return std::make_error_code(std::errc::invalid_argument); }

bool ReaderMatchesSender(std::string_view reader, std::string_view sender) {
  return reader == detail::PeerEndpoint(sender) || (reader == sender && reader == detail::EndpointPrefix(sender));
}

SnapshotManifest ToManifest(const SnapshotMetadata& metadata) {
  return {.index = static_cast<int64_t>(metadata.position.index),
          .term = static_cast<int64_t>(metadata.position.term),
          .peers = metadata.voters.peers,
          .old_peers = metadata.voters.old_peers,
          .files = {}};
}

}  // namespace

namespace detail {

std::error_code MakeSnapshotDirectory(const std::filesystem::path& directory) {
  if (directory.empty()) {
    return std::make_error_code(std::errc::operation_not_supported);
  }

  const auto parent_path = directory.parent_path();
  const auto name = directory.filename();
  const File parent(open(parent_path.empty() ? "." : parent_path.c_str(), kReadDirectory));
  if (parent.Get() < 0) {
    return SysError();
  }

  if (mkdirat(parent.Get(), name.c_str(), 0755) < 0 && errno != EEXIST) {
    return SysError();
  }

  const File snapshot(openat(parent.Get(), name.c_str(), kReadDirectory));
  if (snapshot.Get() < 0) {
    return SysError();
  }

  // Make the directory entry durable before a snapshot can replace the log.
  return SyncDirectory(parent.Get());
}

SnapshotMetadata ToMetadata(const SnapshotManifest& manifest) {
  return {.position = {.term = static_cast<uint64_t>(manifest.term), .index = static_cast<uint64_t>(manifest.index)},
          .voters = {.peers = manifest.peers, .old_peers = manifest.old_peers}};
}

std::error_code DecodeSnapshot(const RpcPacket& packet, DownloadOffer& offer,
                               const AuthorizeSnapshotSource& authorize) {
  InstallSnapshotRequest message;
  if (auto ec = DecodeInstallSnapshot(packet, message)) {
    return ec;
  }

  RemoteSnapshotReader reader;
  if (auto ec = ParseSnapshotUri(message.uri, reader)) {
    return ec;
  }

  const bool allowed = authorize ? authorize(message.group_id, message.server_id, reader.address)
                                 : ReaderMatchesSender(reader.address, message.server_id);
  if (!allowed) {
    return Invalid();
  }

  offer = {.request = {.route = {.group = std::move(message.group_id),
                                 .from = std::move(message.server_id),
                                 .to = std::move(message.peer_id)},
                       .term = static_cast<uint64_t>(message.term),
                       .snapshot = ToMetadata(message.snapshot)},
           .reader = std::move(reader),
           .manifest = std::move(message.snapshot)};
  return {};
}

std::error_code EncodeSnapshot(const std::filesystem::path& storage, const StartSnapshotReader& start,
                               const protocol::SnapshotRequest& request, SnapshotCall& call,
                               std::string_view advertised_address) {
  std::optional<PublishedSnapshot> snapshot;
  if (auto ec = LoadLatestSnapshot(storage, snapshot)) {
    return ec;
  }

  auto manifest = ToManifest(request.snapshot);
  if (!snapshot || !SameSnapshotMetadata(snapshot->manifest, manifest)) {
    return Invalid();
  }

  SnapshotExport offered;
  if (auto ec = start(*snapshot, offered)) {
    return ec;
  }

  return EncodeSnapshotOffer(request, std::move(offered), call, advertised_address);
}

std::error_code EncodeSnapshotOffer(const protocol::SnapshotRequest& request, SnapshotExport offered,
                                    SnapshotCall& call, std::string_view advertised_address) {
  RemoteSnapshotReader reader;
  if (!offered.reader || ParseSnapshotUri(offered.uri, reader)) {
    return Invalid();
  }

  const bool matches = advertised_address.empty() ? ReaderMatchesSender(reader.address, request.route.from)
                                                  : reader.address == advertised_address;
  if (!matches) {
    return Invalid();
  }

  if (auto ec = EncodeInstallSnapshot({.group_id = request.route.group,
                                       .server_id = request.route.from,
                                       .peer_id = request.route.to,
                                       .term = static_cast<int64_t>(request.term),
                                       .snapshot = ToManifest(request.snapshot),
                                       .uri = std::move(offered.uri)},
                                      call.packet)) {
    return ec;
  }

  call.reader = std::move(offered.reader);
  return {};
}

std::error_code EncodeSnapshotReply(const protocol::SnapshotResponse& response, RpcPacket& packet) {
  return EncodeInstallResponse({.term = static_cast<int64_t>(response.term), .success = response.success}, packet);
}

std::error_code DecodeSnapshotReply(const RpcPacket& packet, protocol::SnapshotResponse& response) {
  InstallSnapshotResponse reply;
  if (auto ec = DecodeInstallResponse(packet, reply)) {
    return ec;
  }

  response = {.term = static_cast<uint64_t>(reply.term), .success = reply.success};
  return {};
}

StagedInstall StageInstall(const std::filesystem::path& directory, StagedSnapshot& stage,
                           const FollowerReceiver::LoadSnapshot& load) {
  SnapshotActions actions{.publish = [&stage] { return stage.Publish(); }, .load = {}};
  if (load) {
    actions.load = [&stage, &load] { return load(stage.Directory(), stage.Manifest()); };
  }

  return StageInstall(directory, stage, std::move(actions));
}

StagedInstall StageInstall(const std::filesystem::path& directory, const StagedSnapshot& stage,
                           SnapshotActions actions) {
  return {.verify =
              [&directory, &stage](const SnapshotMetadata& expected) {
                if (stage.Published() || stage.Directory().parent_path() != directory ||
                    !SameSnapshotMetadata(stage.Manifest(), ToManifest(expected))) {
                  return Invalid();
                }

                return std::error_code{};
              },
          .actions = std::move(actions)};
}

CaptureSnapshot CaptureIn(const std::filesystem::path& directory, const StagedSnapshot::Capture& capture) {
  return [&directory, &capture](const SnapshotMetadata& metadata) -> SnapshotPublication {
    if (!capture) {
      return {.error = Invalid()};
    }

    if (auto ec = MakeSnapshotDirectory(directory)) {
      return {.error = ec};
    }

    std::error_code ec;
    auto stage = StagedSnapshot::CaptureLocal(directory, ToManifest(metadata), capture, ec);
    if (ec) {
      return {.error = ec};
    }

    ec = stage->Publish();
    return {.error = ec, .published = stage->Published()};
  };
}

}  // namespace detail

std::error_code FollowerReceiver::BeginSnapshotInstall(const RpcPacket& request,
                                                       std::optional<SnapshotDownloadTask>& download,
                                                       RpcPacket& response, bool* contact) {
  if (contact) {
    *contact = false;
  }

  detail::DownloadOffer offer;
  if (auto ec = detail::DecodeSnapshot(request, offer)) {
    return ec;
  }

  quorumkit::detail::ReplicaState::SnapshotAdmission result;
  const auto prepare = [&] { return detail::MakeSnapshotDirectory(snapshot_directory_); };
  const auto ec = state_->ReceiveSnapshot(std::move(offer.request), prepare, result);
  if (contact) {
    *contact = result.contact;
  }

  if (ec) {
    return ec;
  }

  if (!result.download_id) {
    download.reset();
    return detail::EncodeSnapshotReply(result.reply, response);
  }

  download = SnapshotDownloadTask{.id = *result.download_id,
                                  .reader = std::move(offer.reader),
                                  .expected = std::move(offer.manifest),
                                  .storage = snapshot_directory_};
  return {};
}

std::error_code FollowerReceiver::CompleteSnapshotInstall(uint64_t id, StagedSnapshot* stage, const LoadSnapshot& load,
                                                          RpcPacket& response) {
  const auto install = stage ? std::optional{detail::StageInstall(snapshot_directory_, *stage, load)} : std::nullopt;
  protocol::SnapshotResponse result;
  if (auto ec = state_->InstallSnapshot(id, install ? &*install : nullptr, result)) {
    return ec;
  }

  return detail::EncodeSnapshotReply(result, response);
}

std::error_code FollowerReceiver::SaveSnapshot(uint64_t applied, const StagedSnapshot::Capture& capture) {
  return state_->CaptureAt(applied, detail::CaptureIn(snapshot_directory_, capture));
}

std::error_code FollowerReceiver::MakeSnapshotRequest(std::string_view peer, const StartSnapshotReader& start,
                                                      SnapshotCall& call) {
  if (!start) {
    return Invalid();
  }

  protocol::SnapshotRequest request;
  SnapshotCall next{};
  if (auto ec = state_->BuildSnapshot(peer, request, next.id)) {
    return ec;
  }

  if (auto ec = detail::EncodeSnapshot(snapshot_directory_, start, request, next)) {
    (void)state_->CompleteSnapshot(peer, next.id, nullptr, nullptr);
    return ec;
  }

  call = std::move(next);
  return {};
}

std::error_code FollowerReceiver::FinishSnapshot(std::string_view peer, uint64_t call_id, const RpcPacket* response,
                                                 bool* contact) {
  if (contact) {
    *contact = false;
  }

  Status status;
  if (auto ec = GetStatus(status)) {
    return ec;
  }

  if (status.role != QUORUMKIT_LEADER || !state_->HasPendingSnapshot(peer, call_id)) {
    return {};
  }

  if (!response) {
    return state_->CompleteSnapshot(peer, call_id, nullptr, contact);
  }

  protocol::SnapshotResponse result;
  if (auto ec = detail::DecodeSnapshotReply(*response, result)) {
    (void)state_->CompleteSnapshot(peer, call_id, nullptr, nullptr);
    return ec;
  }

  return state_->CompleteSnapshot(peer, call_id, &result, contact);
}

}  // namespace quorumkit::braft
