#ifndef QUORUMKIT_BRAFT_FOLLOWER_RECEIVER_HPP
#define QUORUMKIT_BRAFT_FOLLOWER_RECEIVER_HPP

#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "quorumkit/braft/append_entries.hpp"
#include "quorumkit/braft/hard_state.hpp"
#include "quorumkit/braft/segment_log.hpp"
#include "quorumkit/braft/snapshot_rpc.hpp"
#include "quorumkit/raft/log_storage.hpp"
#include "quorumkit/raft/replica.hpp"

namespace quorumkit::raft::detail {
class ReplicaState;
}

namespace quorumkit::braft {

using raft::VoterConfiguration;

struct StorageDirectories {
  std::filesystem::path log;
  std::filesystem::path raft_meta;
  std::filesystem::path snapshot;            // Empty disables snapshot storage.
  std::filesystem::path merged_raft_meta{};  // Set only for mixed storage.
};

struct FollowerOptions {
  std::filesystem::path data_directory;
  std::string group_id;
  std::string local_peer;
  raft::LogPosition snapshot{};
  VoterConfiguration snapshot_voters;
  SegmentLog::Options log_options{};

  // Use existing storage directories in place of the ones under data_directory.
  // None may be inside another. The live adapter locks each store and also
  // locks data_directory if given.
  std::optional<StorageDirectories> storage_directories{};

  // Use this LevelDB row in raft_meta. If merged_raft_meta is set, use the
  // LevelDB row there and keep the flat file in raft_meta in sync with it.
  // Requires QUORUMKIT_BUILD_BRAFT_MERGED_META. Leave unset for flat storage.
  std::optional<std::string> merged_meta_key{};

  // Replace the segment log. Set storage_directories and leave its log path
  // empty. The returned store owns its files and must sync required writes.
  std::function<std::unique_ptr<raft::LogStorage>(std::error_code&)> open_log{};

  // Set storage_directories and leave both metadata paths and merged_meta_key
  // unset. The returned store owns its files and their locks.
  std::function<std::unique_ptr<HardStateStorage>(std::error_code&)> open_hard_state{};
};

struct VoteCall {
  uint64_t term;
  std::string body;
  uint64_t round = 0;  // Used for pre-votes.
};

struct AppendCall {
  uint64_t id;
  std::string body;
  std::string attachment;
};

// Own the consensus state and storage for one replica directory. The host
// authenticates the sender and calls the receiver on one thread. The host
// loads the snapshot and passes its position and voter lists on open.
class FollowerReceiver final {
 public:
  // Use the same limits for incoming batches, outgoing batches and local writes.
  [[nodiscard]] static std::unique_ptr<FollowerReceiver> Open(FollowerOptions options, std::error_code& ec,
                                                              AppendEntriesLimits append_limits = {});

  ~FollowerReceiver();

  // A reply is available only after all changed state is durable.
  [[nodiscard]] std::error_code PreVote(std::string_view request, std::string& response);
  [[nodiscard]] std::error_code RequestVote(std::string_view request, std::string& response, bool* granted = nullptr);
  [[nodiscard]] std::error_code AppendEntries(std::string_view request, std::string_view attachment,
                                              std::string& response, bool* leader_contact = nullptr);

  // Call after the election timeout and pre-vote. A successful campaign
  // status always follows a durable self vote.
  [[nodiscard]] std::error_code BeginCampaign(raft::Status& status);
  [[nodiscard]] std::error_code GetStatus(raft::Status& status) const;

  // A pre-vote round starts an election once it has a quorum. The returned
  // campaign status follows a durable self vote.
  [[nodiscard]] std::error_code BeginPreCampaign(raft::Status& status);
  [[nodiscard]] std::error_code MakePreVoteRequest(std::string_view peer, VoteCall& call) const;
  [[nodiscard]] std::error_code ReceivePreVoteReply(std::string_view peer, uint64_t round, uint64_t request_term,
                                                    std::string_view response, raft::Status& status);
  [[nodiscard]] std::error_code MakeVoteRequest(std::string_view peer, VoteCall& call) const;
  [[nodiscard]] std::error_code ReceiveVoteReply(std::string_view peer, uint64_t request_term,
                                                 std::string_view response, raft::Status& status);

  // Append data or a no-op in the leader's term. Return the position only
  // after the log is durable.
  [[nodiscard]] std::error_code AppendLocal(EntryType type, std::string_view payload, raft::LogPosition& position);

  // Catch up added peers before writing a joint record. Once that record
  // commits, write a final record. This call returns after starting the
  // change. Wait for the final configuration index to commit.
  [[nodiscard]] std::error_code ChangeVoters(std::vector<std::string> peers);
  [[nodiscard]] std::error_code CancelVoterCatchup();
  [[nodiscard]] uint64_t ConfigurationIndex() const;
  [[nodiscard]] std::vector<std::string> ReplicationPeers() const;

  // Keep one call in flight per peer. Pass no response on a transport
  // failure to release the call for retry. Replies from old calls are ignored.
  [[nodiscard]] std::error_code MakeAppendRequest(std::string_view peer, std::size_t max_entries, std::size_t max_bytes,
                                                  AppendCall& call);
  [[nodiscard]] std::error_code FinishAppend(std::string_view peer, uint64_t call_id,
                                             std::optional<std::string_view> response, bool* contact = nullptr);
  [[nodiscard]] std::error_code CheckLeaderQuorum(std::span<const std::string_view> contacts);

  // Transfer without a leader lease. Build the request once the target has
  // matched the leader's log and no configuration change is in progress.
  [[nodiscard]] std::error_code TimeoutNow(const RpcPacket& request, RpcPacket& response);
  [[nodiscard]] std::error_code MakeTimeoutNow(std::string_view peer, RpcPacket& request) const;
  [[nodiscard]] std::error_code FinishTimeoutNow(const RpcPacket& response);

  // Use the published snapshot when the next append needs a compacted
  // entry. Keep the returned reader alive until the reply or timeout.
  [[nodiscard]] std::error_code MakeSnapshotRequest(std::string_view peer, const StartSnapshotReader& start,
                                                    SnapshotCall& call);
  [[nodiscard]] std::error_code FinishSnapshot(std::string_view peer, uint64_t call_id, const RpcPacket* response,
                                               bool* contact = nullptr);

  // Capture application state at an applied index and compact through it.
  [[nodiscard]] std::error_code SaveSnapshot(uint64_t applied, const StagedSnapshot::Capture& capture);

  using LoadSnapshot = std::function<std::error_code(const std::filesystem::path&, const SnapshotManifest&)>;

  // A pending download leaves the response untouched. Fetch on a worker,
  // then pass the result back on the replica's thread. Pass no stage if the
  // fetch failed. The load callback cannot call back into the replica.
  [[nodiscard]] std::error_code BeginSnapshotInstall(const RpcPacket& request,
                                                     std::optional<SnapshotDownloadTask>& download, RpcPacket& response,
                                                     bool* contact = nullptr);
  [[nodiscard]] std::error_code CompleteSnapshotInstall(uint64_t id, StagedSnapshot* stage, const LoadSnapshot& load,
                                                        RpcPacket& response);

  // The host reads and applies these entries in index order after the snapshot.
  [[nodiscard]] uint64_t CommitIndex() const;
  [[nodiscard]] std::error_code ReadCommitted(uint64_t index, raft::LogEntry& entry) const;
  [[nodiscard]] std::error_code ReadCommitted(int64_t index, StoredLogRecord& record) const;
  [[nodiscard]] const VoterConfiguration& LatestVoters() const;
  [[nodiscard]] bool ChangingVoters() const;
  [[nodiscard]] bool CatchingUpVoters() const;
  [[nodiscard]] std::optional<std::string> KnownLeader() const;
  [[nodiscard]] std::optional<std::string> PreferredTransferTarget() const;

 private:
  FollowerReceiver(std::filesystem::path snapshot_directory, std::unique_ptr<raft::detail::ReplicaState> state,
                   AppendEntriesLimits append_limits);

  [[nodiscard]] std::error_code VotePacket(std::string_view request, std::string& response, bool pre_vote,
                                           bool* granted);
  [[nodiscard]] std::error_code MakeElectionPacket(std::string_view peer, bool pre_vote, VoteCall& call) const;
  [[nodiscard]] std::error_code ReceiveElectionPacket(std::string_view peer, std::optional<uint64_t> round,
                                                      uint64_t request_term, std::string_view response,
                                                      raft::Status& status);

  std::filesystem::path snapshot_directory_;
  std::unique_ptr<raft::detail::ReplicaState> state_;
  AppendEntriesLimits append_limits_;
};

}  // namespace quorumkit::braft

#endif
