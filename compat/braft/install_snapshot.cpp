#include <fcntl.h>
#include <sys/stat.h>

#include <utility>

#include "file.hpp"
#include "quorumkit/braft/follower_receiver.hpp"
#include "replica_state.hpp"

namespace quorumkit::braft {
namespace {

constexpr int kReadDirectory = O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW;

std::error_code Invalid() { return std::make_error_code(std::errc::invalid_argument); }

bool ReaderMatchesSender(std::string_view reader, std::string_view sender) {
  const auto separator = sender.rfind(':');
  return reader == sender || (separator != std::string_view::npos && reader == sender.substr(0, separator));
}

std::error_code MakeSnapshotDirectory(const std::filesystem::path& data) {
  const detail::File parent(open(data.c_str(), kReadDirectory));
  if (parent.Get() < 0) {
    return detail::SysError();
  }

  if (mkdirat(parent.Get(), "snapshot", 0755) < 0 && errno != EEXIST) {
    return detail::SysError();
  }

  const detail::File snapshot(openat(parent.Get(), "snapshot", kReadDirectory));
  if (snapshot.Get() < 0) {
    return detail::SysError();
  }

  // Make the directory entry durable before a snapshot can replace the log.
  return detail::SyncDirectory(parent.Get());
}

SnapshotManifest ToManifest(const SnapshotMetadata& metadata) {
  return {.index = static_cast<int64_t>(metadata.position.index),
          .term = static_cast<int64_t>(metadata.position.term),
          .peers = metadata.voters.peers,
          .old_peers = metadata.voters.old_peers,
          .files = {}};
}

std::error_code EncodeReply(protocol::SnapshotResponse reply, RpcPacket& response) {
  return EncodeInstallResponse({.term = static_cast<int64_t>(reply.term), .success = reply.success}, response);
}

}  // namespace

std::error_code FollowerReceiver::BeginSnapshotInstall(const RpcPacket& request,
                                                       std::optional<SnapshotDownloadTask>& download,
                                                       RpcPacket& response, bool* contact) {
  if (contact) {
    *contact = false;
  }

  InstallSnapshotRequest message;
  if (auto ec = DecodeInstallSnapshot(request, message)) {
    return ec;
  }

  RemoteSnapshotReader reader;
  if (auto ec = ParseSnapshotUri(message.uri, reader)) {
    return ec;
  }

  if (!ReaderMatchesSender(reader.address, message.server_id)) {
    return Invalid();
  }

  protocol::SnapshotRequest install{
      .route = {.group = std::move(message.group_id),
                .from = std::move(message.server_id),
                .to = std::move(message.peer_id)},
      .term = static_cast<uint64_t>(message.term),
      .snapshot = {.position = {.term = static_cast<uint64_t>(message.snapshot.term),
                                .index = static_cast<uint64_t>(message.snapshot.index)},
                   .voters = {.peers = message.snapshot.peers, .old_peers = message.snapshot.old_peers}}};
  quorumkit::detail::ReplicaState::SnapshotAdmission result;
  const auto ec =
      state_->ReceiveSnapshot(std::move(install), [&] { return MakeSnapshotDirectory(data_directory_); }, result);
  if (contact) {
    *contact = result.contact;
  }

  if (ec) {
    return ec;
  }

  if (!result.download_id) {
    download.reset();
    return EncodeReply(result.reply, response);
  }

  download = SnapshotDownloadTask{.id = *result.download_id,
                                  .reader = std::move(reader),
                                  .expected = std::move(message.snapshot),
                                  .storage = data_directory_ / "snapshot"};
  return {};
}

std::error_code FollowerReceiver::CompleteSnapshotInstall(uint64_t id, StagedSnapshot* stage, const LoadSnapshot& load,
                                                          RpcPacket& response) {
  const StagedInstall install{.verify =
                                  [&](const SnapshotMetadata& expected) {
                                    if (!load || stage->Published() ||
                                        stage->Directory().parent_path() != data_directory_ / "snapshot" ||
                                        !SameSnapshotMetadata(stage->Manifest(), ToManifest(expected))) {
                                      return Invalid();
                                    }

                                    return std::error_code{};
                                  },
                              .actions = {.publish = [&] { return stage->Publish(); },
                                          .load = [&] { return load(stage->Directory(), stage->Manifest()); }}};
  protocol::SnapshotResponse result;
  if (auto ec = state_->InstallSnapshot(id, stage ? &install : nullptr, result)) {
    return ec;
  }

  return EncodeReply(result, response);
}

std::error_code FollowerReceiver::SaveSnapshot(uint64_t applied, const StagedSnapshot::Capture& capture) {
  return state_->CaptureAt(applied, [&](const SnapshotMetadata& metadata) -> SnapshotPublication {
    if (!capture) {
      return {.error = Invalid()};
    }

    if (auto ec = MakeSnapshotDirectory(data_directory_)) {
      return {.error = ec};
    }

    std::error_code ec;
    auto stage = StagedSnapshot::CaptureLocal(data_directory_ / "snapshot", ToManifest(metadata), capture, ec);
    if (ec) {
      return {.error = ec};
    }

    ec = stage->Publish();
    return {.error = ec, .published = stage->Published()};
  });
}

std::error_code FollowerReceiver::MakeSnapshotRequest(std::string_view peer, const StartSnapshotReader& start,
                                                      SnapshotCall& call) {
  if (!start) {
    return Invalid();
  }

  protocol::SnapshotRequest request;
  uint64_t id;
  if (auto ec = state_->BuildSnapshot(peer, request, id)) {
    return ec;
  }

  const auto encode = [&]() -> std::error_code {
    std::optional<PublishedSnapshot> snapshot;
    if (auto ec = LoadLatestSnapshot(data_directory_ / "snapshot", snapshot)) {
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

    RemoteSnapshotReader reader;
    if (!offered.reader || ParseSnapshotUri(offered.uri, reader) ||
        !ReaderMatchesSender(reader.address, request.route.from)) {
      return Invalid();
    }

    SnapshotCall next{.id = id, .packet = {}, .reader = std::move(offered.reader)};
    if (auto ec = EncodeInstallSnapshot({.group_id = std::move(request.route.group),
                                         .server_id = std::move(request.route.from),
                                         .peer_id = std::move(request.route.to),
                                         .term = static_cast<int64_t>(request.term),
                                         .snapshot = std::move(manifest),
                                         .uri = std::move(offered.uri)},
                                        next.packet)) {
      return ec;
    }

    call = std::move(next);
    return {};
  };
  if (auto ec = encode()) {
    (void)state_->CompleteSnapshot(peer, id, nullptr, nullptr);
    return ec;
  }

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

  InstallSnapshotResponse reply;
  if (auto ec = DecodeInstallResponse(*response, reply)) {
    (void)state_->CompleteSnapshot(peer, call_id, nullptr, nullptr);
    return ec;
  }

  const protocol::SnapshotResponse result{.term = static_cast<uint64_t>(reply.term), .success = reply.success};
  return state_->CompleteSnapshot(peer, call_id, &result, contact);
}

}  // namespace quorumkit::braft
