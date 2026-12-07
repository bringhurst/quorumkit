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
  SnapshotAdmission result;
  const auto ec = ReceiveSnapshot(std::move(install), result);
  if (contact) {
    *contact = result.contact;
  }

  if (ec) {
    return ec;
  }

  if (!result.download_id) {
    download.reset();
    return EncodeInstallResponse({.term = static_cast<int64_t>(result.reply.term), .success = result.reply.success},
                                 response);
  }

  download = SnapshotDownloadTask{.id = *result.download_id,
                                  .reader = std::move(reader),
                                  .expected = std::move(message.snapshot),
                                  .storage = options_.data_directory / "snapshot"};
  return {};
}

std::error_code FollowerReceiver::ReceiveSnapshot(protocol::SnapshotRequest request, SnapshotAdmission& result) {
  Status before;
  if (auto ec = GetStatus(before)) {
    return ec;
  }

  if (request.route.group != options_.group_id || request.route.to != options_.local_peer ||
      request.route.from == options_.local_peer) {
    return Invalid();
  }

  const auto term = request.term;
  if (term < durable_.term) {
    result.reply = {.term = durable_.term, .success = false};
    return {};
  }

  const auto after = replica_.HearLeader(term);
  failed_ = true;
  if (auto ec = Persist(after.hard_state)) {
    return ec;
  }

  failed_ = false;
  heard_leader_term_ = term;
  heard_leader_ = std::move(request.route.from);
  result.contact = true;

  if (before.role == QUORUMKIT_LEADER) {
    progress_.clear();
    catching_up_.reset();
  }

  if (request.snapshot.position.index <= committed_) {
    result.reply = {.term = durable_.term, .success = true};
    return {};
  }

  if (snapshot_id_ == std::numeric_limits<uint64_t>::max()) {
    return std::make_error_code(std::errc::value_too_large);
  }

  if (auto ec = MakeSnapshotDirectory(options_.data_directory)) {
    return ec;
  }

  result.download_id = ++snapshot_id_;
  pending_snapshot_ = PendingSnapshot{.id = snapshot_id_, .term = term, .expected = std::move(request.snapshot)};
  return {};
}

std::error_code FollowerReceiver::CompleteSnapshotInstall(uint64_t id, StagedSnapshot* stage, const LoadSnapshot& load,
                                                          RpcPacket& response) {
  protocol::SnapshotResponse result;
  if (auto ec = InstallSnapshot(id, stage, load, result)) {
    return ec;
  }

  return EncodeInstallResponse({.term = static_cast<int64_t>(result.term), .success = result.success}, response);
}

std::error_code FollowerReceiver::InstallSnapshot(uint64_t id, StagedSnapshot* stage, const LoadSnapshot& load,
                                                  protocol::SnapshotResponse& response) {
  Status status;
  if (auto ec = GetStatus(status)) {
    return ec;
  }

  const auto reply = [&](bool success) {
    response = {.term = durable_.term, .success = success};
    return std::error_code{};
  };
  if (!pending_snapshot_ || pending_snapshot_->id != id) {
    return reply(false);
  }

  auto pending = std::move(*pending_snapshot_);
  pending_snapshot_.reset();
  if (pending.term != durable_.term || status.role != QUORUMKIT_FOLLOWER) {
    return reply(false);
  }

  const auto position = pending.expected.position;
  const auto index = position.index;
  if (index <= committed_) {
    return reply(true);
  }

  if (!stage) {
    return reply(false);
  }

  SnapshotManifest expected{.index = static_cast<int64_t>(position.index),
                            .term = static_cast<int64_t>(position.term),
                            .peers = std::move(pending.expected.voters.peers),
                            .old_peers = std::move(pending.expected.voters.old_peers),
                            .files = {}};
  if (!load || stage->Published() || stage->Directory().parent_path() != options_.data_directory / "snapshot" ||
      !SameSnapshotMetadata(stage->Manifest(), expected)) {
    return Invalid();
  }

  const auto boundary = storage_->Term(index).value_or(0);
  const auto keep = replica_.InstallSnapshot(committed_, position, boundary);
  if (!keep) {
    return Invalid();
  }

  failed_ = true;
  if (auto ec = stage->Publish()) {
    return ec;
  }

  if (!*keep) {
    if (auto ec = storage_->ReplaceSuffix(storage_->FirstIndex() - 1, {})) {
      return ec;
    }
  }

  if (auto ec = storage_->CompactPrefix(index + 1)) {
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

  options_.snapshot = position;
  options_.snapshot_voters = {.peers = std::move(expected.peers), .old_peers = std::move(expected.old_peers)};
  if (auto ec = RecoverVoters()) {
    return ec;
  }

  committed_ = index;
  failed_ = false;
  return reply(true);
}

std::error_code FollowerReceiver::SaveSnapshot(uint64_t applied, const StagedSnapshot::Capture& capture) {
  Status status;
  if (auto ec = GetStatus(status)) {
    return ec;
  }

  if (applied <= options_.snapshot.index || applied > committed_ || !capture) {
    return Invalid();
  }

  const auto offset = static_cast<std::size_t>(applied - options_.snapshot.index);
  const auto term = terms_.at(offset - 1);
  VoterConfiguration voters;
  uint64_t index;
  if (auto ec = ReadVotersThrough(applied, voters, index)) {
    failed_ = true;
    return ec;
  }

  if (voters.peers.empty()) {
    return Invalid();
  }

  if (auto ec = MakeSnapshotDirectory(options_.data_directory)) {
    return ec;
  }

  std::error_code ec;
  auto stage = StagedSnapshot::CaptureLocal(options_.data_directory / "snapshot",
                                            {.index = static_cast<int64_t>(applied),
                                             .term = static_cast<int64_t>(term),
                                             .peers = voters.peers,
                                             .old_peers = voters.old_peers,
                                             .files = {}},
                                            capture, ec);
  if (ec) {
    return ec;
  }

  if (auto error = stage->Publish()) {
    failed_ = stage->Published();
    return error;
  }

  failed_ = true;
  if (auto error = storage_->CompactPrefix(applied + 1)) {
    return error;
  }

  terms_.erase(terms_.begin(), terms_.begin() + offset);
  options_.snapshot = {.term = term, .index = applied};
  options_.snapshot_voters = std::move(voters);
  if (configuration_index_ <= applied) {
    configuration_index_ = applied;
  }

  failed_ = false;
  return {};
}

std::error_code FollowerReceiver::MakeSnapshotRequest(std::string_view peer, const StartSnapshotReader& start,
                                                      SnapshotCall& call) {
  Status leader;
  if (auto ec = GetStatus(leader)) {
    return ec;
  }

  if (leader.role != QUORUMKIT_LEADER) {
    return std::make_error_code(std::errc::operation_not_permitted);
  }

  const auto remote = progress_.find(peer);
  if (!start || remote == progress_.end() || remote->second.next > options_.snapshot.index) {
    return Invalid();
  }

  auto& progress = remote->second;
  if (progress.pending) {
    return std::make_error_code(std::errc::operation_in_progress);
  }

  if (replication_id_ == std::numeric_limits<uint64_t>::max()) {
    return std::make_error_code(std::errc::value_too_large);
  }

  std::optional<PublishedSnapshot> snapshot;
  if (auto ec = LoadLatestSnapshot(options_.data_directory / "snapshot", snapshot)) {
    return ec;
  }

  const SnapshotManifest applied{.index = static_cast<int64_t>(options_.snapshot.index),
                                 .term = static_cast<int64_t>(options_.snapshot.term),
                                 .peers = options_.snapshot_voters.peers,
                                 .old_peers = options_.snapshot_voters.old_peers,
                                 .files = {}};
  if (!snapshot || !SameSnapshotMetadata(snapshot->manifest, applied)) {
    return Invalid();
  }

  SnapshotExport offered;
  if (auto ec = start(*snapshot, offered)) {
    return ec;
  }

  RemoteSnapshotReader reader;
  if (!offered.reader || ParseSnapshotUri(offered.uri, reader) ||
      !ReaderMatchesSender(reader.address, options_.local_peer)) {
    return Invalid();
  }

  SnapshotCall next{.id = replication_id_ + 1, .packet = {}, .reader = std::move(offered.reader)};
  const InstallSnapshotRequest request{.group_id = options_.group_id,
                                       .server_id = options_.local_peer,
                                       .peer_id = remote->first,
                                       .term = static_cast<int64_t>(durable_.term),
                                       .snapshot = applied,
                                       .uri = std::move(offered.uri)};
  if (auto ec = EncodeInstallSnapshot(request, next.packet)) {
    return ec;
  }

  replication_id_ = next.id;
  progress.pending = {.id = next.id, .last = options_.snapshot.index, .snapshot = true};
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

  const auto remote = progress_.find(peer);
  if (status.role != QUORUMKIT_LEADER || remote == progress_.end()) {
    return {};
  }

  auto& progress = remote->second;
  if (!progress.pending || !progress.pending->snapshot || progress.pending->id != call_id) {
    return {};
  }

  const auto installed = progress.pending->last;
  progress.pending.reset();
  if (!response) {
    return {};
  }

  InstallSnapshotResponse reply;
  if (auto ec = DecodeInstallResponse(*response, reply)) {
    return ec;
  }

  const auto term = static_cast<uint64_t>(reply.term);
  if (term > durable_.term) {
    return ObserveHigherTerm(term);
  }

  if (term < durable_.term) {
    return {};
  }

  if (contact) {
    *contact = true;
  }

  if (reply.success) {
    progress.confirmed = true;
    progress.matched = installed;
    progress.next = installed + 1;
    return AdvanceCommit(status);
  }

  return {};
}

}  // namespace quorumkit::braft
