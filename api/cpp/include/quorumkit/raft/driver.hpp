#ifndef QUORUMKIT_RAFT_DRIVER_HPP
#define QUORUMKIT_RAFT_DRIVER_HPP

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <variant>
#include <vector>

#include "quorumkit/raft/policy.hpp"
#include "quorumkit/raft/protocol.hpp"
#include "quorumkit/raft/snapshot.hpp"
#include "quorumkit/raft/storage.hpp"

namespace quorumkit::raft {

struct Status;

namespace detail {
class ReplicaState;
struct DriverAccess;
struct RequestOrigin;
struct VoteTicket;

// The packet host owns the reservation. The driver only keeps it alive
// until the host takes the offer or a role change discards the queue.
using OfferCredit = std::shared_ptr<const void>;
using OfferAdmission = std::function<bool(std::string_view, TimeMs, OfferCredit&)>;
}  // namespace detail

struct DriverOptions {
  uint32_t election_timeout_ms = 1000;
  uint32_t election_jitter_ms = 1000;
  uint32_t heartbeat_ms = 100;
  uint64_t seed = 0;
  std::size_t max_entries_per_append = 128;
  std::size_t max_bytes_per_append = 64 * 1024 * 1024;
  // Finish the batch once its data bytes reach this target. Zero turns it off.
  std::size_t append_bytes_target = 0;

  // Zero uses the current election timeout when setting a catch-up deadline.
  uint32_t voter_catchup_timeout_ms = 10000;
  bool renew_voter_catchup = false;
  // Allow a confirmed learner to lag this many entries, past the snapshot base.
  uint32_t voter_catchup_margin = 0;
  bool send_snapshots = true;

  // Wait this long after opening or hearing a leader before voting. Zero
  // turns it off. Use a clock that measures elapsed time at the voter.
  uint32_t voter_holdoff_ms = 0;

  // Zero disables leased reads. Enable only when every voter observes a
  // holdoff longer than this window after accounting for clock rates.
  uint32_t leader_lease_ms = 0;

  // Limit of outstanding data appends per follower. Probes, heartbeats and
  // snapshot installs run alone. One sends each append after the last reply.
  std::size_t max_append_flights = 1;
  // Total entries in outstanding appends per follower. Zero leaves it unset.
  std::size_t max_pending_append_entries = 0;

  // Count both voter lists across all configuration entries in a batch.
  std::size_t max_voters_per_append = 1024;

  // Use the initial voter list as the first leader's barrier. A host that
  // stores its voters in the log can then reopen with an empty list.
  bool record_initial_voters = false;

  // Optional limit on outstanding InstallSnapshot calls across all
  // followers of this leader. Omit for one slot per follower. A positive
  // limit rotates offers among peers waiting behind the snapshot base.
  std::optional<std::size_t> max_snapshot_flights = std::nullopt;

  // Let the current voters commit data during learner catch-up. A busy
  // log can delay promotion until a quiet interval or the deadline.
  // The joint and final writes still run alone. Off by default.
  bool write_during_catchup = false;
};

struct ReplicaConfig {
  std::string group_id;
  std::string local_peer;
  VoterConfiguration initial_voters;
};

struct Following {
  std::string peer;
  uint64_t term;

  bool operator==(const Following&) const = default;
};

using FollowingChanged = std::function<void(const std::optional<Following>&)>;

struct Startup {
  // Return the latest complete published snapshot, if there is one.
  std::function<std::error_code(std::optional<SnapshotMetadata>&)> find_snapshot;
  std::function<std::error_code()> prepare;
  std::function<std::error_code(const SnapshotMetadata&)> load_snapshot;

  // Observe follower transitions before delivering entries from the new leader.
  // An empty value clears the leader. The host handles driver failure and stop.
  FollowingChanged following_changed{};
};

enum class RequestKind { kPreVote, kVote, kAppend, kSnapshot, kTransfer };

struct RequestToken {
  std::string peer;
  RequestKind kind;
  uint64_t term = 0;
  uint64_t round = 0;
  uint64_t id = 0;
  TimeMs queued_at = 0;
  std::shared_ptr<const detail::RequestOrigin> origin{};
  std::shared_ptr<const detail::VoteTicket> vote_ticket{};
  detail::OfferCredit offer_credit{};
};

using Request =
    std::variant<protocol::VoteRequest, protocol::AppendRequest, protocol::SnapshotRequest, protocol::TransferRequest>;
using Reply = std::variant<protocol::VoteResponse, protocol::AppendResponse, protocol::SnapshotResponse,
                           protocol::TransferResponse>;

struct OutboundRequest {
  RequestToken token;
  Request request;
};

enum class Role { kFollower, kCandidate, kLeader };

// A local view of the leader's replication work for one peer.
struct PeerReplication {
  std::string peer;
  uint64_t next_index;  // Start of the next batch or the one in flight.
  uint64_t append_entries;
  bool installing_snapshot;
  std::optional<uint64_t> read_only_from;
  int consecutive_errors = 0;                   // Cleared by a well-formed AppendEntries reply.
  std::optional<TimeMs> last_append_send_ms{};  // Send time of the latest current-term AppendEntries reply.
};

struct ReplicaView {
  Role role;
  uint64_t term;
  LogPosition last_log;
  std::optional<std::string> known_leader;
  VoterConfiguration voters;
  uint64_t configuration_index;
  uint64_t committed;
  uint64_t applied;
  LogPosition snapshot;  // The published log base. Zero before the first snapshot.
  bool changing_voters;
  bool leader_ready;
  bool transferring;
  bool read_only = false;
  std::vector<PeerReplication> replication{};  // Empty on followers and candidates.
};

using SnapshotAdmission = std::variant<protocol::SnapshotResponse, uint64_t>;

// A committed prefix on one open driver. The application freezes its
// state at this position before letting the driver apply more entries.
class SnapshotCut {
 public:
  [[nodiscard]] const SnapshotMetadata& Metadata() const { return metadata_; }

 private:
  friend class Driver;

  SnapshotMetadata metadata_{};
  std::shared_ptr<const detail::RequestOrigin> origin_;
};

class ReadBarrier {
 public:
  [[nodiscard]] LogPosition Position() const { return position_; }

 private:
  friend class Driver;

  LogPosition position_{};
  std::shared_ptr<const detail::RequestOrigin> origin_;
};

class ReadQuorum {
 public:
  ReadQuorum() = default;

 private:
  friend class Driver;

  uint64_t term_ = 0;
  uint64_t configuration_ = 0;
  uint64_t commit_ = 0;
  uint64_t sent_through_ = 0;
  std::shared_ptr<const detail::RequestOrigin> origin_;
};

class MembershipRead {
 private:
  friend class Driver;

  std::variant<ReadQuorum, ReadBarrier> fence_;
};

// Move this job to a storage worker or run it inline. It owns the request
// bytes and keeps the store open. It carries no Lean state or driver callback.
class AppendWrite {
 private:
  struct Ticket {};

 public:
  class Completion {
   private:
    friend class AppendWrite;
    friend class Driver;

    Completion(std::shared_ptr<const Ticket> ticket, std::error_code error);

    std::shared_ptr<const Ticket> ticket_;
    std::error_code error_;
  };

  AppendWrite() = default;
  AppendWrite(AppendWrite&&) noexcept = default;
  AppendWrite& operator=(AppendWrite&&) noexcept = default;

  // A heartbeat or duplicate append in the current term can often run
  // inline. A higher term can require a save even with no new entries.
  [[nodiscard]] bool NeedsStorage() const { return ticket_ && needs_storage_; }

  // Run once. Cancel can consume an unstarted job without writing to disk.
  [[nodiscard]] Completion Run() &&;
  [[nodiscard]] Completion Cancel() &&;

 private:
  friend class Driver;

  std::shared_ptr<const Ticket> ticket_;
  bool needs_storage_ = false;
  std::function<std::error_code()> run_;
};

// The host owns the clock, authenticated transport, and application. Call
// on one thread with nondecreasing times. Drain the outbox after each event.
// Callbacks run on this thread and must not reenter the driver or throw.
// If an exception escapes a snapshot write or install, discard the driver
// and reopen the latest complete store. The change may already be durable.
class Driver final {
 public:
  using Apply = std::function<std::error_code(uint64_t index, LogEntry entry)>;
  using Appended = std::function<void(LogPosition)>;

  struct Proposal {
    uint64_t expected_term;
    std::string_view payload;
  };

  [[nodiscard]] static std::unique_ptr<Driver> Open(ReplicaConfig replica, DriverOptions options,
                                                    std::unique_ptr<Storage> storage, const Startup& startup,
                                                    TimeMs now, Apply apply, std::error_code& ec);
  ~Driver();

  [[nodiscard]] std::error_code Tick(TimeMs now);

  // Change the local timers without starting an election or changing term.
  [[nodiscard]] std::error_code SetElectionTiming(TimeMs now, uint32_t timeout_ms, uint32_t jitter_ms,
                                                  uint32_t heartbeat_ms);
  // Change a follower's local timers and request one pre-vote at the new
  // deadline. Incoming heartbeats may reset the normal election timer.
  [[nodiscard]] std::error_code ScheduleCampaign(TimeMs now, uint32_t timeout_ms, uint32_t jitter_ms,
                                                 uint32_t heartbeat_ms);
  [[nodiscard]] std::optional<TimeMs> NextDeadline() const;
  [[nodiscard]] std::vector<OutboundRequest> TakeRequests();

  [[nodiscard]] std::error_code ReceiveVote(TimeMs now, const protocol::VoteRequest& request, bool pre_vote,
                                            protocol::VoteResponse& reply);
  [[nodiscard]] std::error_code ReceiveAppend(TimeMs now, const protocol::AppendHeader& header,
                                              std::span<const LogEntryView> entries, protocol::AppendResponse& reply);
  // Move the request into an empty job. While a job is pending, defer
  // other events and reads. The driver reports operation_in_progress for
  // busy calls. No outbox or deadline is available. Drain the worker before
  // reopening the store.
  [[nodiscard]] std::error_code PrepareAppend(TimeMs now, protocol::AppendRequest request, AppendWrite& write);
  // Finish on the driver thread. A stale completion returns invalid_argument.
  // An I/O or cancel result stops the driver without assigning a reply.
  [[nodiscard]] std::error_code CompleteAppend(TimeMs now, const AppendWrite::Completion& completion,
                                               protocol::AppendResponse& reply);
  [[nodiscard]] std::error_code ReceiveTransfer(TimeMs now, const protocol::TransferRequest& request,
                                                protocol::TransferResponse& reply);

  // Return the unchanged token to the instance that issued it. Ignore replies
  // for other instances and consume each election ticket at most once.
  // Pass no reply on a transport failure or timeout.
  [[nodiscard]] std::error_code Complete(TimeMs now, const RequestToken& token, const Reply* reply);
  // Use the transport's send time for diagnostics instead of queued_at.
  // Use the same clock for all send times on this driver.
  [[nodiscard]] std::error_code Complete(TimeMs now, const RequestToken& token, const Reply* reply,
                                         TimeMs transport_send_ms);

  // Return a reply or a download ID. Stage the payload off-thread and
  // complete the install with the same ID. Driver reopen never reuses a
  // download ID in this process. Pass no stage if the download fails.
  [[nodiscard]] std::error_code BeginSnapshotInstall(TimeMs now, protocol::SnapshotRequest request,
                                                     const std::function<std::error_code()>& prepare,
                                                     SnapshotAdmission& admission);
  // Optional progress belongs to this call, including on error. A stale
  // ticket or an already covered cut has no new suffix decision. A load
  // callback can queue activation. Finish that work before replying.
  [[nodiscard]] std::error_code CompleteSnapshotInstall(TimeMs now, uint64_t id, const StagedInstall* stage,
                                                        protocol::SnapshotResponse& reply,
                                                        InstallProgress* progress = nullptr);

  // Inspect one sample without advancing the clock or starting work. A
  // due plan asks the host to reserve space and freeze usage.applied.
  // Sample again after another event. On error leave plan untouched.
  [[nodiscard]] std::error_code PlanSnapshot(TimeMs now, const SnapshotPolicy& policy, SnapshotCheck request,
                                             SnapshotPlan& plan) const;

  // The cut includes the last applied entry. At INT64_MAX the next log
  // index would not fit on disk. Refuse that cut before calling capture.
  [[nodiscard]] std::error_code SaveSnapshot(TimeMs now, const CaptureSnapshot& capture);

  // For a slow save, prepare a cut on the driver thread. Write the frozen
  // state and its metadata to private files on a storage thread. Drop the
  // cut on failure. The driver can keep serving requests during the write.
  [[nodiscard]] std::error_code PrepareSnapshot(TimeMs now, SnapshotCut& cut);

  // Return to the same driver thread. Publish and sync these files in the
  // callback. A foreign cut or a position already covered by a snapshot
  // returns invalid_argument without invoking publish. A failure after
  // publication stops the driver. Drain writers before reopening the store.
  [[nodiscard]] std::error_code PublishSnapshot(TimeMs now, const SnapshotCut& cut, const CaptureSnapshot& publish);

  // Pause new data proposals on this replica. Followers report the setting
  // in heartbeat replies. Configuration changes and snapshots remain active.
  [[nodiscard]] std::error_code SetReadOnly(bool read_only);

  // Appended runs once the local log is durable, before any inline apply.
  // A term match fences proposals across elections.
  [[nodiscard]] std::error_code Submit(TimeMs now, uint64_t expected_term, std::string_view payload,
                                       LogPosition& position, const Appended& appended = {});

  // Pass the writes already waiting in the host queue. The driver borrows
  // their bytes until return. An empty batch, a stale term or a batch over
  // either append limit fails before the first write. Send a lone write
  // right away. The driver never waits for a second one.
  //
  // After the whole save, set last and call appended once per position in
  // order before any Apply. A failed save stops the driver without either
  // notification. Recovery may find a prefix of the batch on disk. Each
  // entry commits separately. Report success only after it applies.
  [[nodiscard]] std::error_code SubmitBatch(TimeMs now, std::span<const Proposal> proposals, LogPosition& last,
                                            const Appended& appended = {});

  // Append a no-op after the read arrives. Keep the barrier with the request.
  [[nodiscard]] std::error_code AppendReadBarrier(TimeMs now, uint64_t expected_term, ReadBarrier& barrier);
  // The barrier belongs to the driver that appended it. A pending barrier
  // returns resource_unavailable_try_again. On success, read the application
  // state before processing another driver event.
  [[nodiscard]] std::error_code CheckReadBarrier(const ReadBarrier& barrier) const;

  // Start a round after the read arrives. Replication replies from requests
  // already queued do not count. Keep the token with this read and driver.
  [[nodiscard]] std::error_code BeginReadQuorum(TimeMs now, uint64_t expected_term, ReadQuorum& read);
  // Wait on resource_unavailable_try_again. On success, read the local
  // application state before processing another driver event.
  [[nodiscard]] std::error_code CheckReadQuorum(const ReadQuorum& read) const;
  // Advance the local clock and check with a fresh elapsed-time sample.
  // On success, read application state before processing another event.
  [[nodiscard]] std::error_code CheckReadLease(TimeMs now, uint64_t expected_term);

  // Start a fresh quorum round. A joint or uncommitted configuration
  // needs a log barrier. Keep the token with this request and driver.
  [[nodiscard]] std::error_code BeginMembershipRead(TimeMs now, uint64_t expected_term, MembershipRead& read);
  // Wait on resource_unavailable_try_again. Only success sets view.
  // The driver samples membership at its apply cursor during this check.
  [[nodiscard]] std::error_code CheckMembershipRead(const MembershipRead& read, MembershipView& view) const;

  // Pass a stable view from CheckMembershipRead. The driver checks the
  // group, term, configuration index and voters as it reserves the change.
  // A busy leader returns operation_in_progress. A stale approval on an
  // idle leader returns operation_not_permitted. Read the applied list
  // again to confirm completion.
  [[nodiscard]] std::error_code ChangeVoters(TimeMs now, const MembershipView& expected,
                                             std::vector<std::string> peers);

  // Cancel only before a joint configuration is written.
  [[nodiscard]] std::error_code CancelVoterCatchup(TimeMs now, uint64_t expected_term);
  // Transfer to another voter is unsupported with voter holdoff enabled.
  [[nodiscard]] std::error_code TransferLeadership(TimeMs now, uint64_t expected_term, std::optional<std::string> peer);
  [[nodiscard]] bool TransferInProgress() const;
  [[nodiscard]] std::error_code GetView(ReplicaView& view) const;
  // Sample between events. An outstanding append worker owns the store
  // until completion. Leave usage untouched on failure.
  [[nodiscard]] std::error_code GetLogUsage(LogUsage& usage) const;
  [[nodiscard]] uint64_t AppliedIndex() const;

  // Has this voter applied a committed position from the same group?
  // Pass a position from a successful application or voter change. A
  // proposal alone can be overwritten. A snapshot covers earlier entries
  // without keeping their terms. Give a new history a new group name.
  // On resource_unavailable_try_again, drive the voter and check again.
  // Success gives a lower bound on local state. It makes no quorum call.
  [[nodiscard]] std::error_code CheckApplied(std::string_view group, LogPosition position) const;

  // Find the first data entry from index through the local applied index.
  // Return result_out_of_range if index was compacted. An empty result means
  // there is no data entry in the range. Indexes start at one.
  // This reads local history and does not establish a linearizable read.
  [[nodiscard]] std::error_code ReadAppliedData(uint64_t index, std::optional<AppliedData>& entry) const;

 private:
  friend struct detail::DriverAccess;

  struct PendingAppend;
  enum class ReadSubject { kApplication, kMembership };

  [[nodiscard]] std::error_code BeginRound(TimeMs now, uint64_t term, ReadSubject subject, ReadQuorum& read);
  [[nodiscard]] std::error_code CheckRound(const ReadQuorum& read, ReadSubject subject) const;

  struct Transfer {
    std::string peer;
    uint64_t id;
    TimeMs deadline;
    bool sent = false;
  };

  Driver(std::unique_ptr<detail::ReplicaState> replica, std::string self, DriverOptions options, TimeMs now,
         uint64_t applied, Apply apply, FollowingChanged following_changed);

  [[nodiscard]] std::error_code StoreReady() const;
  [[nodiscard]] std::error_code GetStatus(Status& status) const;
  [[nodiscard]] bool ExpectsReply(const RequestToken& token, TimeMs now, const Status& status) const;
  [[nodiscard]] std::error_code AdvanceClock(TimeMs now);
  [[nodiscard]] std::error_code BeginEvent(TimeMs now, Status& before);
  [[nodiscard]] std::error_code EndEvent(Status before, std::error_code result, bool reset_election = false);
  void StopEvent(std::error_code error);
  [[nodiscard]] std::error_code SaveSnapshotAt(TimeMs now, uint64_t through, const CaptureSnapshot& capture);
  [[nodiscard]] std::error_code CheckLeader(uint64_t expected_term, Status before) const;
  [[nodiscard]] std::error_code AppendProposals(TimeMs now, EntryKind kind, std::span<const Proposal> proposals,
                                                LogPosition& last, const Appended& appended);
  [[nodiscard]] std::error_code QueueVotes(bool pre_vote);
  [[nodiscard]] std::error_code QueueAppends();
  [[nodiscard]] std::error_code QueueSnapshot(std::string_view peer, detail::OfferCredit credit = {});
  [[nodiscard]] std::error_code OfferSnapshots(std::span<std::string_view> waiting);
  [[nodiscard]] std::error_code QueueTransfer(uint64_t term);
  [[nodiscard]] std::error_code CheckQuorum();
  [[nodiscard]] std::error_code ApplyCommitted();

  void ObserveRoleChange(const Status& before, const Status& after, bool reset_election);
  void ObserveFollowing(const Status& status);
  [[nodiscard]] std::error_code StartLeadership();
  void UpdateQuorumDeadline(bool became_leader);

  void ResetElection();
  [[nodiscard]] TimeMs ElectionDeadline() const;
  [[nodiscard]] bool HoldingVotes() const;
  void ResetVoterCatchup();
  [[nodiscard]] std::error_code UpdateElectionTiming(TimeMs now, uint32_t timeout_ms, uint32_t jitter_ms,
                                                     uint32_t heartbeat_ms, bool campaign);

  std::unique_ptr<detail::ReplicaState> replica_;
  const std::shared_ptr<const detail::RequestOrigin> origin_;
  std::unique_ptr<PendingAppend> pending_append_;
  std::string self_;
  DriverOptions options_;
  Apply apply_;
  FollowingChanged following_changed_;
  std::optional<Following> following_;
  std::vector<OutboundRequest> outgoing_;
  std::map<std::string, std::shared_ptr<const detail::VoteTicket>, std::less<>> pending_votes_;
  std::map<std::string, TimeMs, std::less<>> last_contact_;
  std::string last_snapshot_peer_;
  // The native host can check the cost of the whole packet before the
  // driver assigns a transfer ticket. Stock file transfers run separately.
  detail::OfferAdmission snapshot_credit_;
  TimeMs now_;
  TimeMs vote_wait_started_;
  TimeMs election_deadline_;
  std::optional<TimeMs> campaign_deadline_;
  TimeMs heartbeat_deadline_ = 0;
  std::optional<TimeMs> quorum_deadline_;
  uint64_t quorum_configuration_index_ = 0;
  uint64_t applied_;
  uint64_t first_change_ = 0;
  LogUsage::Changes changes_{};
  uint64_t leader_barrier_ = 0;
  uint64_t random_state_;
  uint64_t transfer_id_ = 0;
  std::optional<Transfer> transfer_;
  std::optional<TimeMs> catchup_deadline_;
  std::error_code stop_error_;
};

}  // namespace quorumkit::raft

#endif
