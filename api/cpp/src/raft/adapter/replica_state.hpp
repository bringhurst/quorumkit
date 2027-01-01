#ifndef QUORUMKIT_REPLICA_STATE_HPP
#define QUORUMKIT_REPLICA_STATE_HPP

#include <map>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "quorumkit/raft/driver.hpp"
#include "quorumkit/raft/protocol.hpp"
#include "quorumkit/raft/recovery.hpp"
#include "quorumkit/raft/replica.hpp"
#include "quorumkit/raft/snapshot.hpp"

namespace quorumkit::raft::detail {

struct ReplicaOptions {
  std::string group_id;
  std::string local_peer;
  LogPosition snapshot{};
  VoterConfiguration snapshot_voters;
  uint32_t voter_catchup_margin = 0;
  bool write_during_catchup = false;
};

// Private state shared by the driver and the legacy follower entry points.
// One instance owns the Lean handle and all durable changes for a replica.
class ReplicaState final {
 public:
  [[nodiscard]] static std::unique_ptr<ReplicaState> Open(ReplicaOptions options, std::unique_ptr<Storage> storage,
                                                          const VerifySnapshot& verify, std::error_code& ec);

  struct SnapshotAdmission {
    std::optional<uint64_t> download_id;
    protocol::SnapshotResponse reply{};  // Used when no download is needed.
    bool contact = false;
  };

  struct AppendBatch {
    uint64_t id;
    protocol::AppendRequest request;
  };

  [[nodiscard]] std::error_code BeginCampaign(Status& status);
  [[nodiscard]] std::error_code GetStatus(Status& status) const;
  [[nodiscard]] std::error_code BeginPreCampaign(Status& status);
  [[nodiscard]] std::error_code AppendLocal(EntryKind kind, std::string_view payload, LogPosition& position);
  [[nodiscard]] std::error_code AppendLocal(std::span<LogEntryView> entries, LogPosition& last);
  [[nodiscard]] MembershipView LocalChangeGuard() const;
  [[nodiscard]] std::error_code ChangeVoters(const MembershipView& expected, bool transferring,
                                             std::vector<std::string> peers, std::size_t max_bytes,
                                             std::size_t max_voters);
  [[nodiscard]] std::error_code CancelVoterCatchup();
  [[nodiscard]] uint64_t ConfigurationIndex() const;
  [[nodiscard]] std::vector<std::string> ReplicationPeers() const;
  [[nodiscard]] std::vector<PeerReplication> ReplicationView() const;
  [[nodiscard]] std::error_code SetReadOnly(bool read_only);
  [[nodiscard]] bool ReadOnly(Status status) const;
  [[nodiscard]] std::error_code CheckLeaderQuorum(std::span<const std::string_view> contacts);
  [[nodiscard]] bool HasReadQuorum(uint64_t sent_through) const;
  [[nodiscard]] bool HasReadLease(TimeMs now, uint32_t window_ms) const;
  [[nodiscard]] uint64_t ReplicationSequence() const { return replication_id_; }
  [[nodiscard]] uint64_t CommitIndex() const;
  [[nodiscard]] bool FromReopen(uint64_t index) const { return index <= recovered_through_; }
  [[nodiscard]] LogPosition SnapshotPosition() const { return options_.snapshot; }
  [[nodiscard]] std::optional<uint64_t> BytesThrough(uint64_t index) const { return storage_->BytesThrough(index); }
  [[nodiscard]] const VoterConfiguration& SnapshotVoters() const { return options_.snapshot_voters; }
  [[nodiscard]] std::error_code CheckApplied(std::string_view group, LogPosition position, uint64_t applied) const;
  [[nodiscard]] std::error_code ReadCommitted(uint64_t index, LogEntry& entry) const;
  [[nodiscard]] const VoterConfiguration& LatestVoters() const;
  [[nodiscard]] std::error_code ReadMembership(uint64_t applied, MembershipView& view) const;
  [[nodiscard]] bool PendingConfiguration() const;
  [[nodiscard]] bool ChangingVoters() const;
  [[nodiscard]] bool CatchingUpVoters() const;
  [[nodiscard]] std::vector<std::string_view> LaggingLearners(uint64_t tip) const;
  [[nodiscard]] std::optional<std::string> KnownLeader() const;
  [[nodiscard]] std::optional<std::string> PreferredTransferTarget() const;

  [[nodiscard]] std::error_code Vote(const protocol::VoteRequest& request, protocol::VoteResponse& response,
                                     bool pre_vote, bool hold_vote = false);
  [[nodiscard]] std::error_code MakeElectionRequest(std::string_view peer, bool pre_vote,
                                                    protocol::VoteRequest& request, uint64_t& round) const;
  [[nodiscard]] std::error_code ReceiveElectionReply(std::string_view peer, std::optional<uint64_t> round,
                                                     uint64_t request_term, const protocol::VoteResponse& response,
                                                     Status& status);
  struct AppendWrites {
    std::optional<TermVote> vote;
    uint64_t keep;
    std::size_t skip;

    [[nodiscard]] std::error_code Run(Storage& storage, std::span<const LogEntryView> entries) const;
  };

  struct PreparedAppend {
    Replica next;
    AppendWrites writes;
    std::optional<uint64_t> commit;
    std::vector<uint64_t> suffix_terms;
    std::size_t keep_terms;
    bool recover_voters;
    bool heartbeat;
  };

  // The driver keeps all other storage calls off this store until completion.
  [[nodiscard]] std::shared_ptr<Storage> PinStorage() const { return storage_; }
  [[nodiscard]] std::optional<PreparedAppend> PrepareReceiveAppend(const protocol::AppendHeader& header,
                                                                   std::span<const LogEntryView> entries,
                                                                   std::error_code& ec);
  [[nodiscard]] std::error_code FinishReceiveAppend(const protocol::AppendHeader& header, PreparedAppend plan,
                                                    std::error_code written, protocol::AppendResponse& response,
                                                    bool& leader_contact);
  [[nodiscard]] std::error_code ReceiveAppend(const protocol::AppendHeader& header,
                                              std::span<const LogEntryView> entries, protocol::AppendResponse& response,
                                              bool& leader_contact);

  struct AppendLimits {
    std::size_t entries;
    std::size_t bytes;
    std::size_t voters;
    std::size_t target_bytes = 0;
    std::size_t flights = 1;
    std::size_t pending_entries = 0;

    [[nodiscard]] bool TakePayload(LogEntryView entry);
  };

  // One QueueAppends pass sees one log and one set of payload limits.
  // Each peer may have a different starting index and flight budget.
  struct SharedAppend {
    uint64_t next = 0;
    std::size_t limit = 0;
    protocol::EntryBatch entries;
  };

  [[nodiscard]] std::error_code BuildAppend(std::string_view peer, AppendLimits limits, AppendBatch& batch,
                                            std::optional<TimeMs> lease_send_time = {}, SharedAppend* shared = nullptr);
  [[nodiscard]] std::error_code CompleteAppend(std::string_view peer, uint64_t call_id,
                                               const protocol::AppendResponse* response, bool* contact,
                                               std::optional<TimeMs> send_ms = {});
  [[nodiscard]] bool HasPendingAppend(std::string_view peer, uint64_t call_id) const;
  [[nodiscard]] std::error_code ReceiveTransfer(const protocol::TransferRequest& request,
                                                protocol::TransferResponse& response, bool hold_vote = false);
  [[nodiscard]] std::error_code BuildTransfer(std::string_view peer, protocol::TransferRequest& request) const;
  [[nodiscard]] std::error_code CompleteTransfer(const protocol::TransferResponse& response);
  [[nodiscard]] std::error_code ReceiveSnapshot(protocol::SnapshotRequest request,
                                                const std::function<std::error_code()>& prepare,
                                                SnapshotAdmission& result);
  [[nodiscard]] std::error_code InstallSnapshot(uint64_t id, const StagedInstall* stage,
                                                protocol::SnapshotResponse& response,
                                                InstallProgress* progress = nullptr);
  // Call after GetStatus succeeds, before leaving the current event.
  [[nodiscard]] std::error_code SnapshotAt(uint64_t applied, SnapshotMetadata& metadata);
  [[nodiscard]] std::error_code CaptureAt(uint64_t applied, const CaptureSnapshot& capture);
  [[nodiscard]] std::error_code BuildSnapshot(std::string_view peer, protocol::SnapshotRequest& request, uint64_t& id);
  [[nodiscard]] bool HasPendingSnapshot(std::string_view peer, uint64_t id) const;
  [[nodiscard]] std::size_t SnapshotFlights() const;
  [[nodiscard]] bool ReplayingSnapshot(uint64_t applied) const;
  [[nodiscard]] bool NoteSnapshotOffer(std::string_view peer, uint64_t id);
  [[nodiscard]] std::error_code CompleteSnapshot(std::string_view peer, uint64_t id,
                                                 const protocol::SnapshotResponse* response, bool* contact);

 private:
  struct PendingSnapshot {
    uint64_t id;
    uint64_t term;
    SnapshotMetadata expected;
  };

  struct LeaseContact {
    TimeMs sent;
    uint64_t configuration;
  };

  struct PendingAppend {
    uint64_t id;
    uint64_t previous;
    uint64_t last;
    std::optional<LeaseContact> lease_contact{};
  };

  struct SnapshotFlight {
    uint64_t id;
    uint64_t last;
  };

  struct Progress {
    uint64_t peer_number;
    uint64_t next;
    uint64_t matched = 0;
    uint64_t last_append_ack = 0;
    int consecutive_errors = 0;
    bool confirmed = false;
    bool probing = true;
    std::optional<uint64_t> read_only_from{};
    std::optional<TimeMs> last_append_send_ms{};
    std::vector<PendingAppend> appends{};
    std::optional<SnapshotFlight> snapshot{};
    // The last image offered until this peer reaches the tip. Only the
    // optional local capture scheduler uses it. It proves no contact.
    uint64_t replay_base = 0;
    uint64_t encoded_base = 0;  // Last whole native packet on this route. For counting retries only.
    std::optional<LeaseContact> lease_contact{};

    void RecordError();
  };

  ReplicaState(ReplicaOptions options, TermVote durable, Replica replica, std::unique_ptr<Storage> storage,
               std::vector<std::string> peer_ids);

  [[nodiscard]] std::error_code StartCampaign(std::optional<uint64_t> round, Status& status);
  [[nodiscard]] std::error_code RecoverVoters();
  [[nodiscard]] std::error_code ReadVotersThrough(uint64_t index, VoterConfiguration& voters,
                                                  uint64_t& configuration_index) const;
  [[nodiscard]] std::optional<TermVote> NextTermVote(quorumkit::raft::HardState state) const;
  [[nodiscard]] std::error_code Persist(quorumkit::raft::HardState state);
  [[nodiscard]] std::error_code ObserveHigherTerm(uint64_t term);
  [[nodiscard]] uint64_t PeerNumber(std::string_view peer);
  void StartReplication(Status leader);
  void StopReplication();
  void AddReplicationPeers(std::span<const std::string> peers, uint64_t next);
  void PruneReplicationPeers();
  [[nodiscard]] std::error_code CheckChange(const MembershipView& expected, bool transferring) const;
  [[nodiscard]] uint64_t LearnerBarrier(uint64_t tip) const;
  [[nodiscard]] std::error_code ReadBatch(uint64_t next, uint64_t last, AppendLimits limits,
                                          std::optional<uint64_t> read_only_from, protocol::EntryBatch& entries);
  [[nodiscard]] std::error_code CheckCommit(Status leader);
  [[nodiscard]] std::error_code AdvanceCommit(Status leader);
  [[nodiscard]] std::error_code AppendConfiguration(Status& leader, std::span<const uint64_t> new_voters);
  [[nodiscard]] std::error_code WriteLocal(uint64_t previous, std::span<const LogEntryView> entries);

  ReplicaOptions options_;
  TermVote durable_;
  Replica replica_;
  std::shared_ptr<Storage> storage_;
  std::vector<uint64_t> terms_;
  uint64_t recovered_through_ = 0;  // Last surviving entry from the opening log.
  std::vector<std::string> peer_ids_;
  VoterConfiguration voters_;
  uint64_t configuration_index_;
  uint64_t committed_;
  bool local_read_only_ = false;
  std::map<std::string, Progress, std::less<>> progress_;
  std::optional<std::vector<std::string>> catching_up_;
  uint64_t replication_id_ = 0;
  std::optional<PendingSnapshot> pending_snapshot_;
  uint64_t heard_leader_term_ = 0;
  std::string heard_leader_;
  uint64_t pre_vote_round_ = 0;
  bool failed_ = false;
};

}  // namespace quorumkit::raft::detail

#endif
