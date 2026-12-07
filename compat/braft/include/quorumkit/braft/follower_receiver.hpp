#ifndef QUORUMKIT_BRAFT_FOLLOWER_RECEIVER_HPP
#define QUORUMKIT_BRAFT_FOLLOWER_RECEIVER_HPP

#include <map>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "quorumkit/braft/segment_log.hpp"
#include "quorumkit/braft/snapshot_rpc.hpp"
#include "quorumkit/protocol.hpp"
#include "quorumkit/replica.hpp"
#include "quorumkit/snapshot.hpp"
#include "quorumkit/storage.hpp"

namespace quorumkit::braft {

using quorumkit::VoterConfiguration;

struct FollowerOptions {
  std::filesystem::path data_directory;
  std::string group_id;
  std::string local_peer;
  LogPosition snapshot{};
  VoterConfiguration snapshot_voters;
  SegmentLog::Options log_options{};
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
  [[nodiscard]] static std::unique_ptr<FollowerReceiver> Open(FollowerOptions options, std::error_code& ec);

  // A reply is available only after all changed state is durable.
  [[nodiscard]] std::error_code PreVote(std::string_view request, std::string& response);
  [[nodiscard]] std::error_code RequestVote(std::string_view request, std::string& response, bool* granted = nullptr);
  [[nodiscard]] std::error_code AppendEntries(std::string_view request, std::string_view attachment,
                                              std::string& response, bool* leader_contact = nullptr);

  // Call after the election timeout and pre-vote. A successful campaign
  // status always follows a durable self vote.
  [[nodiscard]] std::error_code BeginCampaign(Status& status);
  [[nodiscard]] std::error_code GetStatus(Status& status) const;

  // A pre-vote round starts an election once it has a quorum. The returned
  // campaign status follows a durable self vote.
  [[nodiscard]] std::error_code BeginPreCampaign(Status& status);
  [[nodiscard]] std::error_code MakePreVoteRequest(std::string_view peer, VoteCall& call) const;
  [[nodiscard]] std::error_code ReceivePreVoteReply(std::string_view peer, uint64_t round, uint64_t request_term,
                                                    std::string_view response, Status& status);
  [[nodiscard]] std::error_code MakeVoteRequest(std::string_view peer, VoteCall& call) const;
  [[nodiscard]] std::error_code ReceiveVoteReply(std::string_view peer, uint64_t request_term,
                                                 std::string_view response, Status& status);

  // Append data or a no-op in the leader's term. Return the position only
  // after the log is durable.
  [[nodiscard]] std::error_code AppendLocal(EntryType type, std::string_view payload, LogPosition& position);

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
  [[nodiscard]] std::error_code ReadCommitted(uint64_t index, LogEntry& entry) const;
  [[nodiscard]] std::error_code ReadCommitted(int64_t index, StoredLogRecord& record) const;
  [[nodiscard]] const VoterConfiguration& LatestVoters() const;
  [[nodiscard]] bool ChangingVoters() const;
  [[nodiscard]] bool CatchingUpVoters() const;
  [[nodiscard]] std::optional<std::string> KnownLeader() const;
  [[nodiscard]] std::optional<std::string> PreferredTransferTarget() const;

 private:
  struct PendingSnapshot {
    uint64_t id;
    uint64_t term;
    SnapshotMetadata expected;
  };

  struct SnapshotAdmission {
    std::optional<uint64_t> download_id;
    protocol::SnapshotResponse reply{};  // Used when no download is needed.
    bool contact = false;
  };

  struct AppendBatch {
    uint64_t id;
    protocol::AppendRequest request;
  };

  struct PendingReplication {
    uint64_t id;
    uint64_t last;
    bool snapshot = false;
  };

  struct Progress {
    uint64_t next;
    uint64_t matched = 0;
    bool confirmed = false;
    std::optional<PendingReplication> pending{};
  };

  FollowerReceiver(FollowerOptions options, TermVote durable, Replica replica, std::unique_ptr<Storage> storage,
                   std::vector<std::string> peer_ids);

  [[nodiscard]] std::error_code Vote(const protocol::VoteRequest& request, protocol::VoteResponse& response,
                                     bool pre_vote);
  [[nodiscard]] std::error_code VotePacket(std::string_view request, std::string& response, bool pre_vote,
                                           bool* granted);
  [[nodiscard]] std::error_code StartCampaign(std::optional<uint64_t> round, Status& status);
  [[nodiscard]] std::error_code MakeElectionRequest(std::string_view peer, bool pre_vote,
                                                    protocol::VoteRequest& request, uint64_t& round) const;
  [[nodiscard]] std::error_code MakeElectionPacket(std::string_view peer, bool pre_vote, VoteCall& call) const;
  [[nodiscard]] std::error_code ReceiveElectionReply(std::string_view peer, std::optional<uint64_t> round,
                                                     uint64_t request_term, const protocol::VoteResponse& response,
                                                     Status& status);
  [[nodiscard]] std::error_code ReceiveElectionPacket(std::string_view peer, std::optional<uint64_t> round,
                                                      uint64_t request_term, std::string_view response, Status& status);
  [[nodiscard]] std::error_code ReceiveAppend(const protocol::AppendHeader& header,
                                              std::span<const LogEntryView> entries, protocol::AppendResponse& response,
                                              bool& leader_contact);
  [[nodiscard]] std::error_code BuildAppend(std::string_view peer, std::size_t max_entries, std::size_t max_bytes,
                                            AppendBatch& batch);
  [[nodiscard]] std::error_code CompleteAppend(std::string_view peer, uint64_t call_id,
                                               const protocol::AppendResponse* response, bool* contact);
  [[nodiscard]] bool HasPendingAppend(std::string_view peer, uint64_t call_id) const;
  [[nodiscard]] std::error_code ReceiveTransfer(const protocol::TransferRequest& request,
                                                protocol::TransferResponse& response);
  [[nodiscard]] std::error_code BuildTransfer(std::string_view peer, protocol::TransferRequest& request) const;
  [[nodiscard]] std::error_code CompleteTransfer(const protocol::TransferResponse& response);
  [[nodiscard]] std::error_code ReceiveSnapshot(protocol::SnapshotRequest request,
                                                const std::function<std::error_code()>& prepare,
                                                SnapshotAdmission& result);
  [[nodiscard]] std::error_code InstallSnapshot(uint64_t id, const StagedInstall* stage,
                                                protocol::SnapshotResponse& response);
  [[nodiscard]] std::error_code CaptureAt(uint64_t applied, const CaptureSnapshot& capture);
  [[nodiscard]] std::error_code BuildSnapshot(std::string_view peer, protocol::SnapshotRequest& request, uint64_t& id);
  [[nodiscard]] bool HasPendingSnapshot(std::string_view peer, uint64_t id) const;
  [[nodiscard]] std::error_code CompleteSnapshot(std::string_view peer, uint64_t id,
                                                 const protocol::SnapshotResponse* response, bool* contact);

  [[nodiscard]] std::error_code RecoverVoters();
  [[nodiscard]] std::error_code ReadVotersThrough(uint64_t index, VoterConfiguration& voters,
                                                  uint64_t& configuration_index) const;
  [[nodiscard]] std::error_code Persist(quorumkit::HardState state);
  [[nodiscard]] std::error_code ObserveHigherTerm(uint64_t term);
  [[nodiscard]] uint64_t PeerNumber(std::string_view peer);
  void StartReplication(Status leader);
  void AddReplicationPeers(std::span<const std::string> peers, uint64_t next);
  void PruneReplicationPeers();
  [[nodiscard]] std::error_code CheckCommit(Status leader);
  [[nodiscard]] std::error_code AdvanceCommit(Status leader);
  [[nodiscard]] std::error_code AppendConfiguration(Status& leader, std::span<const uint64_t> new_voters);
  [[nodiscard]] std::error_code WriteLocal(uint64_t previous, LogEntryView entry);

  FollowerOptions options_;
  TermVote durable_;
  Replica replica_;
  std::unique_ptr<Storage> storage_;
  std::vector<uint64_t> terms_;
  std::vector<std::string> peer_ids_;
  VoterConfiguration voters_;
  uint64_t configuration_index_;
  uint64_t committed_;
  std::map<std::string, Progress, std::less<>> progress_;
  std::optional<std::vector<std::string>> catching_up_;
  uint64_t replication_id_ = 0;
  uint64_t snapshot_id_ = 0;
  std::optional<PendingSnapshot> pending_snapshot_;
  uint64_t heard_leader_term_ = 0;
  std::string heard_leader_;
  uint64_t pre_vote_round_ = 0;
  bool failed_ = false;
};

}  // namespace quorumkit::braft

#endif
