#ifndef QUORUMKIT_BRAFT_DRIVER_HPP
#define QUORUMKIT_BRAFT_DRIVER_HPP

#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <system_error>
#include <vector>

#include "quorumkit/braft/follower_receiver.hpp"
#include "quorumkit/braft/message.hpp"
#include "quorumkit/braft/snapshot_backend.hpp"
#include "quorumkit/raft/driver.hpp"

namespace quorumkit::braft {

using TimeMs = uint64_t;

struct DriverOptions {
  uint32_t election_timeout_ms = 1000;
  uint32_t election_jitter_ms = 1000;
  uint32_t heartbeat_ms = 100;
  uint64_t seed = 0;
  std::size_t max_entries_per_append = AppendEntriesLimits{}.max_entries;
  std::size_t max_bytes_per_append = AppendEntriesLimits{}.max_bytes;
  std::size_t append_bytes_target = 0;
  StartSnapshotReader start_snapshot_reader{};
  // Zero uses the election timeout at the start of the change.
  uint32_t voter_catchup_timeout_ms = 10000;
  bool renew_voter_catchup = false;
  uint32_t voter_catchup_margin = 0;

  // Delay votes and campaigns after open or leader contact. Zero turns it off.
  uint32_t voter_holdoff_ms = 0;
  // Enable local leased reads. Set a window shorter than the voter holdoff.
  uint32_t leader_lease_ms = 0;

  // The address used by this replica's snapshot reader. With an empty
  // value, offers must use the endpoint in the local braft ID.
  std::string snapshot_address{};
  // Check the reader address before accepting an incoming snapshot offer.
  // With no policy, the address must match the sender's braft endpoint.
  AuthorizeSnapshotSource authorize_snapshot_source{};

  // Limit outstanding data appends per follower.
  std::size_t max_append_flights = 1;
  // Total entries in outstanding appends per follower. Zero leaves it unset.
  std::size_t max_pending_append_entries = 0;

  // Own publication and application snapshot I/O. Use startup callbacks
  // and provide a separate snapshot directory for staging downloads.
  // Leave start_snapshot_reader unset when using a backend.
  std::shared_ptr<SnapshotBackend> snapshot_backend{};

  std::size_t max_voters_per_append = AppendEntriesLimits{}.max_voters;
  bool record_initial_voters = false;

  [[nodiscard]] AppendEntriesLimits AppendLimits() const {
    return {max_entries_per_append, max_bytes_per_append, max_voters_per_append};
  }
};

struct RequestToken {
  std::string peer;
  RpcMethod method;
  uint64_t term = 0;
  uint64_t round = 0;
  uint64_t replication_id = 0;
  uint64_t transfer_id = 0;
  TimeMs queued_at = 0;
  std::shared_ptr<const void> snapshot_reader{};
  std::shared_ptr<const raft::detail::RequestOrigin> origin{};
  std::shared_ptr<const raft::detail::VoteTicket> vote_ticket{};
};

struct OutboundRequest {
  RequestToken token;
  RpcPacket packet;
};

struct ReplicaView {
  raft::Status status;
  std::optional<std::string> known_leader;
  raft::VoterConfiguration voters;
  uint64_t configuration_index;
  uint64_t committed;
  uint64_t applied;
  raft::LogPosition snapshot;
  bool changing_voters;
  bool leader_ready;
  bool transferring;
  bool read_only = false;
  std::vector<raft::PeerReplication> replication{};
};

// Own the private files for one local checkpoint. Destroying an unfinished
// job removes its stage. The job never borrows the driver or live state.
class SnapshotWrite final {
 public:
  // Run once on a storage thread. Write only the state frozen at prepare.
  [[nodiscard]] std::error_code Run(const StagedSnapshot::Capture& write);

 private:
  friend class Driver;

  raft::SnapshotCut cut_;
  std::filesystem::path directory_;
  std::unique_ptr<StagedSnapshot> stage_;
};

// Call on one thread. The host owns the clock, network, and application.
// Drain requests after each call and pass the token back with each result.
// Apply runs on the same thread and must not call back into the driver.
class Driver final {
 public:
  using Apply = std::function<std::error_code(uint64_t index, const StoredLogRecord& record)>;
  using Appended = std::function<void(raft::LogPosition)>;
  using Proposal = raft::Driver::Proposal;

  struct StartupCallbacks {
    std::function<std::error_code()> prepare;
    FollowerReceiver::LoadSnapshot load;
    raft::FollowingChanged following_changed{};
  };

  // The live host passes startup callbacks to select and load the published
  // snapshot. A direct caller can pass an already loaded snapshot in replica.
  [[nodiscard]] static std::unique_ptr<Driver> Open(FollowerOptions replica, DriverOptions options, TimeMs now,
                                                    Apply apply, std::error_code& ec,
                                                    const StartupCallbacks* startup = nullptr);
  ~Driver();

  [[nodiscard]] std::error_code Tick(TimeMs now);
  [[nodiscard]] std::error_code SetReadOnly(bool read_only);
  [[nodiscard]] std::error_code SetElectionTiming(TimeMs now, uint32_t timeout_ms, uint32_t jitter_ms,
                                                  uint32_t heartbeat_ms);
  [[nodiscard]] std::error_code ScheduleCampaign(TimeMs now, uint32_t timeout_ms, uint32_t jitter_ms,
                                                 uint32_t heartbeat_ms);
  [[nodiscard]] std::error_code Receive(TimeMs now, RpcMethod method, const RpcPacket& request, RpcPacket& response);

  // Prepare an AppendEntries packet on the replica thread. The job owns
  // the bytes. Pause this driver until the job runs and its completion
  // returns to the replica thread. Reply only after CompleteAppend succeeds.
  [[nodiscard]] std::error_code PrepareAppend(TimeMs now, const RpcPacket& request, raft::AppendWrite& write);
  [[nodiscard]] std::error_code CompleteAppend(TimeMs now, const raft::AppendWrite::Completion& completion,
                                               RpcPacket& response);

  [[nodiscard]] std::error_code Complete(TimeMs now, const RequestToken& token, const std::optional<RpcPacket>& reply);
  [[nodiscard]] std::error_code Complete(TimeMs now, const RequestToken& token, const std::optional<RpcPacket>& reply,
                                         TimeMs transport_send_ms);
  [[nodiscard]] std::vector<OutboundRequest> TakeRequests();

  // Route InstallSnapshot here instead of Receive. A download task leaves
  // the RPC pending while the worker stages the files.
  [[nodiscard]] std::error_code BeginSnapshotInstall(TimeMs now, const RpcPacket& request,
                                                     std::optional<SnapshotDownloadTask>& download,
                                                     RpcPacket& response);
  [[nodiscard]] std::error_code CompleteSnapshotInstall(TimeMs now, uint64_t id, StagedSnapshot* stage,
                                                        const FollowerReceiver::LoadSnapshot& load,
                                                        RpcPacket& response);
  // Capture application state on the driver thread at AppliedIndex(). The
  // callback must not call back into the driver.
  [[nodiscard]] std::error_code SaveSnapshot(TimeMs now, const StagedSnapshot::Capture& capture);

  // For local files, freeze the application at AppliedIndex() and hand
  // the job to a storage thread. Finish a successful write on this driver.
  // Drain and destroy private stages before the next open of this store.
  [[nodiscard]] std::error_code PrepareSnapshot(TimeMs now, SnapshotWrite& write);
  [[nodiscard]] std::error_code PublishSnapshot(TimeMs now, SnapshotWrite& write);
  [[nodiscard]] std::optional<TimeMs> NextDeadline() const;

  // The position identifies a durable local entry. Appended runs before
  // Apply so a host can register the completion for a single-voter commit.
  // A matching term fences proposals across elections.
  [[nodiscard]] std::error_code Submit(TimeMs now, uint64_t expected_term, std::string_view payload,
                                       raft::LogPosition& position, const Appended& appended = {});

  // Share a local save across queued writes. As in raft::Driver::SubmitBatch,
  // register each position after all segments sync and before the first Apply.
  // A failed save can leave a prefix on disk and requires reopening the log.
  [[nodiscard]] std::error_code SubmitBatch(TimeMs now, std::span<const Proposal> proposals, raft::LogPosition& last,
                                            const Appended& appended = {});

  // The catch-up timeout cancels a change only before the joint record.
  // Check the view to learn whether the target configuration committed.
  [[nodiscard]] std::error_code AppendReadBarrier(TimeMs now, uint64_t expected_term, raft::ReadBarrier& barrier);
  [[nodiscard]] std::error_code CheckReadBarrier(const raft::ReadBarrier& barrier) const;
  [[nodiscard]] std::error_code BeginReadQuorum(TimeMs now, uint64_t expected_term, raft::ReadQuorum& read);
  [[nodiscard]] std::error_code CheckReadQuorum(const raft::ReadQuorum& read) const;
  [[nodiscard]] std::error_code CheckReadLease(TimeMs now, uint64_t expected_term);

  [[nodiscard]] std::error_code ChangeVoters(TimeMs now, uint64_t expected_term, std::vector<std::string> peers);
  [[nodiscard]] std::error_code CancelVoterCatchup(TimeMs now, uint64_t expected_term);

  // Pause proposals and membership changes for one election timeout. Send
  // TimeoutNow once the target catches up. Pass no peer to select the voter
  // with the highest confirmed match. Observe the new leader by term.
  // Transfer to another voter is unsupported with voter holdoff enabled.
  [[nodiscard]] std::error_code TransferLeadership(TimeMs now, uint64_t expected_term, std::optional<std::string> peer);
  [[nodiscard]] bool TransferInProgress() const;
  [[nodiscard]] std::error_code GetView(ReplicaView& view) const;
  [[nodiscard]] std::error_code GetStatus(raft::Status& status) const;
  [[nodiscard]] uint64_t AppliedIndex() const;
  [[nodiscard]] std::error_code ReadAppliedData(uint64_t index, std::optional<raft::AppliedData>& entry) const;

 private:
  Driver(std::unique_ptr<raft::Driver> driver, std::filesystem::path snapshot_directory, DriverOptions options);

  std::unique_ptr<raft::Driver> driver_;
  std::filesystem::path snapshot_directory_;
  StartSnapshotReader start_;
  AppendEntriesLimits append_limits_;
  std::string snapshot_address_;
  AuthorizeSnapshotSource authorize_snapshot_source_;
  std::shared_ptr<SnapshotBackend> snapshot_backend_;
};

}  // namespace quorumkit::braft

#endif
