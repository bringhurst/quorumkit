#include <fcntl.h>
#include <sys/stat.h>

#include <utility>

#include "packets.hpp"
#include "peer_endpoint.hpp"
#include "quorumkit/braft/driver.hpp"
#include "replica_state.hpp"
#include "storage/file.hpp"

namespace quorumkit::braft {
namespace {

constexpr int kReadDirectory = O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW;

std::error_code Invalid() { return std::make_error_code(std::errc::invalid_argument); }

bool ReaderMatchesSender(std::string_view reader, std::string_view sender) {
  return reader == detail::PeerEndpoint(sender) || (reader == sender && reader == detail::EndpointPrefix(sender));
}

SnapshotManifest ToManifest(const raft::SnapshotMetadata& metadata) {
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

raft::SnapshotMetadata ToMetadata(const SnapshotManifest& manifest) {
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
                               const raft::protocol::SnapshotRequest& request, SnapshotCall& call,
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

std::error_code EncodeSnapshotOffer(const raft::protocol::SnapshotRequest& request, SnapshotExport offered,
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

raft::StagedInstall StageInstall(const std::filesystem::path& directory, StagedSnapshot& stage,
                                 const FollowerReceiver::LoadSnapshot& load) {
  raft::SnapshotActions actions{.publish = [&stage] { return stage.Publish(); }, .load = {}};
  if (load) {
    actions.load = [&stage, &load] { return load(stage.Directory(), stage.Manifest()); };
  }

  return StageInstall(directory, stage, std::move(actions));
}

raft::StagedInstall StageInstall(const std::filesystem::path& directory, const StagedSnapshot& stage,
                                 raft::SnapshotActions actions) {
  return {.verify =
              [&directory, &stage](const raft::SnapshotMetadata& expected) {
                if (stage.Publication() != SnapshotPublication::kUnchanged ||
                    stage.Directory().parent_path() != directory ||
                    !SameSnapshotMetadata(stage.Manifest(), ToManifest(expected))) {
                  return Invalid();
                }

                return std::error_code{};
              },
          .actions = std::move(actions)};
}

// Build the same private image for inline and background saves. Only
// the driver thread can make the directory visible to recovery.
static std::unique_ptr<StagedSnapshot> WriteImage(const std::filesystem::path& directory,
                                                  const raft::SnapshotMetadata& metadata,
                                                  const StagedSnapshot::Capture& capture, std::error_code& ec) {
  if (!capture) {
    ec = Invalid();
    return {};
  }

  if ((ec = MakeSnapshotDirectory(directory))) {
    return {};
  }

  return StagedSnapshot::CaptureLocal(directory, ToManifest(metadata), capture, ec);
}

raft::CaptureSnapshot CaptureIn(const std::filesystem::path& directory, const StagedSnapshot::Capture& capture) {
  return [&directory, &capture](const raft::SnapshotMetadata& metadata) -> raft::SnapshotPublication {
    std::error_code ec;
    auto stage = WriteImage(directory, metadata, capture, ec);
    if (ec) {
      return {.error = ec};
    }

    ec = stage->Publish();
    // The driver must stop on error if either name could survive.
    return {.error = ec, .published = stage->Publication() != SnapshotPublication::kUnchanged};
  };
}

}  // namespace detail

std::error_code SnapshotWrite::Run(const StagedSnapshot::Capture& write) {
  if (directory_.empty()) {
    return Invalid();
  }

  std::error_code ec;
  stage_ = detail::WriteImage(std::exchange(directory_, {}), cut_.Metadata(), write, ec);
  return ec;
}

std::error_code Driver::PrepareSnapshot(TimeMs now, SnapshotWrite& write) {
  if (snapshot_backend_ || snapshot_directory_.empty()) {
    return std::make_error_code(std::errc::operation_not_supported);
  }

  SnapshotWrite job;
  if (auto ec = driver_->PrepareSnapshot(now, job.cut_)) {
    return ec;
  }

  job.directory_ = snapshot_directory_;
  write = std::move(job);
  return {};
}

std::error_code Driver::PublishSnapshot(TimeMs now, SnapshotWrite& write) {
  auto* stage = write.stage_.get();
  if (!stage || stage->Publication() != SnapshotPublication::kUnchanged ||
      stage->Directory().parent_path() != snapshot_directory_) {
    return Invalid();
  }

  return driver_->PublishSnapshot(now, write.cut_, [stage](const auto& expected) -> raft::SnapshotPublication {
    if (!SameSnapshotMetadata(stage->Manifest(), ToManifest(expected))) {
      return {.error = Invalid()};
    }

    const auto ec = stage->Publish();
    return {.error = ec, .published = stage->Publication() != SnapshotPublication::kUnchanged};
  });
}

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

  raft::detail::ReplicaState::SnapshotAdmission result;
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
  raft::protocol::SnapshotResponse result;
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

  raft::protocol::SnapshotRequest request;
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

  raft::Status status;
  if (auto ec = GetStatus(status)) {
    return ec;
  }

  if (status.role != QUORUMKIT_RAFT_LEADER || !state_->HasPendingSnapshot(peer, call_id)) {
    return {};
  }

  if (!response) {
    return state_->CompleteSnapshot(peer, call_id, nullptr, contact);
  }

  raft::protocol::SnapshotResponse result;
  if (auto ec = detail::DecodeSnapshotReply(*response, result)) {
    (void)state_->CompleteSnapshot(peer, call_id, nullptr, nullptr);
    return ec;
  }

  return state_->CompleteSnapshot(peer, call_id, &result, contact);
}

}  // namespace quorumkit::braft
