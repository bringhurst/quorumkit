#include "quorumkit/braft/follower_receiver.hpp"

#include <utility>

#include "entry_kind.hpp"
#include "peer_lists.hpp"
#include "replica_state.hpp"
#include "snapshot_payload.hpp"
#include "storage/segment_storage.hpp"

namespace quorumkit::braft {
namespace {

// The host loaded a snapshot and tells us which voters it found there.
// Can recovery discard a conflicting log? Check that the image on disk
// names the same term, index and both voter lists before we let it do so.
std::error_code CheckPublishedSnapshot(const FollowerOptions& options, const std::filesystem::path& directory,
                                       raft::LogPosition position) {
  std::optional<PublishedSnapshot> snapshot;
  if (auto ec = detail::LoadRestorableSnapshot(directory, snapshot)) {
    return ec;
  }

  const SnapshotManifest recovered{.index = static_cast<int64_t>(position.index),
                                   .term = static_cast<int64_t>(position.term),
                                   .peers = options.snapshot_voters.peers,
                                   .old_peers = options.snapshot_voters.old_peers,
                                   .files = {}};
  if (!snapshot || !SameSnapshotMetadata(snapshot->manifest, recovered)) {
    return std::make_error_code(std::errc::invalid_argument);
  }

  return {};
}

}  // namespace

FollowerReceiver::FollowerReceiver(std::filesystem::path snapshot_directory,
                                   std::unique_ptr<raft::detail::ReplicaState> state, AppendEntriesLimits append_limits)
    : snapshot_directory_(std::move(snapshot_directory)), state_(std::move(state)), append_limits_(append_limits) {}

FollowerReceiver::~FollowerReceiver() = default;

std::unique_ptr<FollowerReceiver> FollowerReceiver::Open(FollowerOptions options, std::error_code& ec,
                                                         AppendEntriesLimits append_limits) {
  if (!detail::ValidReplica(options.local_peer) || !detail::ValidPeers(options.snapshot_voters.peers) ||
      !detail::ValidPeers(options.snapshot_voters.old_peers) || !append_limits.Valid()) {
    ec = std::make_error_code(std::errc::invalid_argument);
    return {};
  }

  auto paths = detail::StoragePaths(options);
  if (paths.snapshot.empty() && (options.snapshot.index != 0 || options.snapshot.term != 0)) {
    ec = std::make_error_code(std::errc::invalid_argument);
    return {};
  }

  if ((ec = detail::CheckReplicaStoragePaths(options, paths))) {
    return {};
  }

  auto storage = detail::OpenStorage(paths, options, ec);
  if (!storage) {
    return {};
  }

  auto snapshot_voters = options.snapshot_voters;
  const auto verify = [&](raft::LogPosition position) {
    return CheckPublishedSnapshot(options, paths.snapshot, position);
  };
  auto state = raft::detail::ReplicaState::Open({.group_id = std::move(options.group_id),
                                                 .local_peer = std::move(options.local_peer),
                                                 .snapshot = options.snapshot,
                                                 .snapshot_voters = std::move(snapshot_voters)},
                                                std::move(storage), verify, ec);
  if (!state) {
    return {};
  }

  return std::unique_ptr<FollowerReceiver>(
      new FollowerReceiver(std::move(paths.snapshot), std::move(state), append_limits));
}

std::error_code FollowerReceiver::AppendLocal(EntryType type, std::string_view payload, raft::LogPosition& position) {
  if (type != EntryType::kData && type != EntryType::kNoOp) {
    return std::make_error_code(std::errc::invalid_argument);
  }

  if (payload.size() > append_limits_.max_bytes) {
    return std::make_error_code(std::errc::message_size);
  }

  return state_->AppendLocal(detail::ToEntryKind(type), payload, position);
}

std::error_code FollowerReceiver::BeginCampaign(raft::Status& status) { return state_->BeginCampaign(status); }

std::error_code FollowerReceiver::GetStatus(raft::Status& status) const { return state_->GetStatus(status); }

std::error_code FollowerReceiver::BeginPreCampaign(raft::Status& status) { return state_->BeginPreCampaign(status); }

std::error_code FollowerReceiver::ChangeVoters(std::vector<std::string> peers) {
  if (!detail::ValidPeers(peers)) {
    return std::make_error_code(std::errc::invalid_argument);
  }

  return state_->ChangeVoters(state_->LocalChangeGuard(), /*transferring=*/false, std::move(peers),
                              append_limits_.max_bytes, append_limits_.max_voters);
}

std::error_code FollowerReceiver::CancelVoterCatchup() { return state_->CancelVoterCatchup(); }

uint64_t FollowerReceiver::ConfigurationIndex() const { return state_->ConfigurationIndex(); }

std::vector<std::string> FollowerReceiver::ReplicationPeers() const { return state_->ReplicationPeers(); }

std::error_code FollowerReceiver::CheckLeaderQuorum(std::span<const std::string_view> contacts) {
  return state_->CheckLeaderQuorum(contacts);
}

uint64_t FollowerReceiver::CommitIndex() const { return state_->CommitIndex(); }

std::error_code FollowerReceiver::ReadCommitted(uint64_t index, raft::LogEntry& entry) const {
  return state_->ReadCommitted(index, entry);
}

std::error_code FollowerReceiver::ReadCommitted(int64_t index, StoredLogRecord& record) const {
  raft::LogEntry entry;
  if (auto ec = ReadCommitted(static_cast<uint64_t>(index), entry)) {
    return ec;
  }

  return detail::ToStoredRecord(std::move(entry), record);
}

const raft::VoterConfiguration& FollowerReceiver::LatestVoters() const { return state_->LatestVoters(); }

bool FollowerReceiver::ChangingVoters() const { return state_->ChangingVoters(); }

bool FollowerReceiver::CatchingUpVoters() const { return state_->CatchingUpVoters(); }

std::optional<std::string> FollowerReceiver::KnownLeader() const { return state_->KnownLeader(); }

std::optional<std::string> FollowerReceiver::PreferredTransferTarget() const {
  return state_->PreferredTransferTarget();
}

}  // namespace quorumkit::braft
