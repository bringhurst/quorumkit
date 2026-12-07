#include <fcntl.h>
#include <sys/stat.h>

#include <limits>
#include <utility>

#include "file.hpp"
#include "quorumkit/braft/follower_receiver.hpp"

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

}  // namespace

std::error_code FollowerReceiver::BeginSnapshotInstall(const RpcPacket& request,
                                                       std::optional<SnapshotDownloadTask>& download,
                                                       RpcPacket& response, bool* contact) {
  Status before;
  if (auto ec = GetStatus(before)) {
    return ec;
  }

  if (contact) {
    *contact = false;
  }

  InstallSnapshotRequest message;
  if (auto ec = DecodeInstallSnapshot(request, message)) {
    return ec;
  }

  if (message.group_id != options_.group_id || message.peer_id != options_.local_peer ||
      message.server_id == options_.local_peer) {
    return Invalid();
  }

  RemoteSnapshotReader reader;
  if (auto ec = ParseSnapshotUri(message.uri, reader)) {
    return ec;
  }

  if (!ReaderMatchesSender(reader.address, message.server_id)) {
    return Invalid();
  }

  if (message.term < durable_.term) {
    download.reset();
    return EncodeInstallResponse({.term = durable_.term, .success = false}, response);
  }

  const auto after = replica_.HearLeader(static_cast<uint64_t>(message.term));
  failed_ = true;
  if (auto ec = Persist(after.hard_state)) {
    return ec;
  }

  failed_ = false;
  if (contact) {
    *contact = true;
  }

  if (before.role == QUORUMKIT_LEADER) {
    progress_.clear();
    catching_up_.reset();
  }

  if (static_cast<uint64_t>(message.snapshot.index) <= committed_) {
    download.reset();
    return EncodeInstallResponse({.term = durable_.term, .success = true}, response);
  }

  if (snapshot_id_ == std::numeric_limits<uint64_t>::max()) {
    return std::make_error_code(std::errc::value_too_large);
  }

  if (auto ec = MakeSnapshotDirectory(options_.data_directory)) {
    return ec;
  }

  pending_snapshot_ = PendingSnapshot{.id = ++snapshot_id_, .term = message.term, .expected = message.snapshot};
  download = SnapshotDownloadTask{.id = snapshot_id_,
                                  .reader = std::move(reader),
                                  .expected = std::move(message.snapshot),
                                  .storage = options_.data_directory / "snapshot"};
  return {};
}

std::error_code FollowerReceiver::CompleteSnapshotInstall(uint64_t id, StagedSnapshot* stage, const LoadSnapshot& load,
                                                          RpcPacket& response) {
  Status status;
  if (auto ec = GetStatus(status)) {
    return ec;
  }

  if (!pending_snapshot_ || pending_snapshot_->id != id) {
    return EncodeInstallResponse({.term = durable_.term, .success = false}, response);
  }

  auto pending = std::move(*pending_snapshot_);
  pending_snapshot_.reset();
  if (pending.term != durable_.term || status.role != QUORUMKIT_FOLLOWER) {
    return EncodeInstallResponse({.term = durable_.term, .success = false}, response);
  }

  const auto index = static_cast<uint64_t>(pending.expected.index);
  const auto term = static_cast<uint64_t>(pending.expected.term);
  if (index <= committed_) {
    return EncodeInstallResponse({.term = durable_.term, .success = true}, response);
  }

  if (!stage) {
    return EncodeInstallResponse({.term = durable_.term, .success = false}, response);
  }

  if (!load || stage->Published() || stage->Directory().parent_path() != options_.data_directory / "snapshot" ||
      !SameSnapshotMetadata(stage->Manifest(), pending.expected)) {
    return Invalid();
  }

  const auto boundary = log_->Term(pending.expected.index).value_or(0);
  const auto keep =
      replica_.InstallSnapshot(committed_, {.term = term, .index = index}, static_cast<uint64_t>(boundary));
  if (!keep) {
    return Invalid();
  }

  failed_ = true;
  if (auto ec = stage->Publish()) {
    return ec;
  }

  if (!*keep) {
    if (auto ec = log_->ReplaceSuffix(log_->FirstIndex() - 1, {})) {
      return ec;
    }
  }

  if (auto ec = log_->CompactPrefix(pending.expected.index + 1)) {
    return ec;
  }

  if (auto ec = load(stage->Directory(), stage->Manifest())) {
    return ec;
  }

  if (*keep) {
    const auto count = static_cast<std::size_t>(index - options_.snapshot.index);
    terms_.erase(terms_.begin(), terms_.begin() + count);
  } else {
    terms_.clear();
  }

  options_.snapshot = {.term = term, .index = index};
  options_.snapshot_voters = {.peers = std::move(pending.expected.peers),
                              .old_peers = std::move(pending.expected.old_peers)};
  if (auto ec = RecoverVoters()) {
    return ec;
  }

  committed_ = index;
  auto ec = EncodeInstallResponse({.term = durable_.term, .success = true}, response);
  failed_ = static_cast<bool>(ec);
  return ec;
}

}  // namespace quorumkit::braft
