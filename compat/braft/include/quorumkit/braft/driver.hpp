#ifndef QUORUMKIT_BRAFT_DRIVER_HPP
#define QUORUMKIT_BRAFT_DRIVER_HPP

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <system_error>
#include <vector>

#include "quorumkit/braft/follower_receiver.hpp"
#include "quorumkit/braft/message.hpp"

namespace quorumkit::braft {

using TimeMs = uint64_t;

struct DriverOptions {
  uint32_t election_timeout_ms = 1000;
  uint32_t election_jitter_ms = 1000;
  uint32_t heartbeat_ms = 100;
  uint64_t seed = 0;
  std::size_t max_entries_per_append = 128;
  std::size_t max_bytes_per_append = 64 * 1024 * 1024;
  StartSnapshotReader start_snapshot_reader{};
  uint32_t voter_catchup_timeout_ms = 10000;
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
};

struct OutboundRequest {
  RequestToken token;
  RpcPacket packet;
};

struct ReplicaView {
  Status status;
  std::optional<std::string> known_leader;
  VoterConfiguration voters;
  uint64_t configuration_index;
  uint64_t committed;
  uint64_t applied;
  bool changing_voters;
  bool leader_ready;
  bool transferring;
};

// Call on one thread. The host owns the clock, network, and application.
// Drain requests after each call and pass the token back with each result.
// Apply runs on the same thread and must not call back into the driver.
class Driver final {
 public:
  using Apply = std::function<std::error_code(uint64_t index, const StoredLogRecord& record)>;
  using Appended = std::function<void(LogPosition)>;

  [[nodiscard]] static std::unique_ptr<Driver> Open(FollowerOptions replica, DriverOptions options, TimeMs now,
                                                    Apply apply, std::error_code& ec);

  [[nodiscard]] std::error_code Tick(TimeMs now);
  [[nodiscard]] std::error_code Receive(TimeMs now, RpcMethod method, const RpcPacket& request, RpcPacket& response);
  [[nodiscard]] std::error_code Complete(TimeMs now, const RequestToken& token, const std::optional<RpcPacket>& reply);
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
  [[nodiscard]] std::optional<TimeMs> NextDeadline() const;

  // The position identifies a durable local entry. Appended runs before
  // Apply so a host can register the completion for a single-voter commit.
  // A matching term fences proposals across elections.
  [[nodiscard]] std::error_code Submit(TimeMs now, uint64_t expected_term, std::string_view payload,
                                       LogPosition& position, const Appended& appended = {});
  // The catch-up timeout cancels a change only before the joint record.
  // Check the view to learn whether the target configuration committed.
  [[nodiscard]] std::error_code ChangeVoters(TimeMs now, uint64_t expected_term, std::vector<std::string> peers);
  [[nodiscard]] std::error_code CancelVoterCatchup(TimeMs now, uint64_t expected_term);

  // Pause proposals and membership changes for one election timeout. Send
  // TimeoutNow once the target catches up. Pass no peer to select the voter
  // with the highest confirmed match. Observe the new leader by term.
  [[nodiscard]] std::error_code TransferLeadership(TimeMs now, uint64_t expected_term, std::optional<std::string> peer);
  [[nodiscard]] bool TransferInProgress() const;
  [[nodiscard]] std::error_code GetView(ReplicaView& view) const;
  [[nodiscard]] std::error_code GetStatus(Status& status) const;
  [[nodiscard]] uint64_t AppliedIndex() const;

 private:
  struct Transfer {
    std::string peer;
    uint64_t id;
    TimeMs deadline;
    bool sent = false;
  };

  Driver(std::unique_ptr<FollowerReceiver> replica, std::string self, DriverOptions options, TimeMs now,
         uint64_t applied, Apply apply);

  [[nodiscard]] std::error_code BeginEvent(TimeMs now, Status& before);
  [[nodiscard]] std::error_code EndEvent(Status before, std::error_code result, bool reset_election = false);
  [[nodiscard]] std::error_code CheckLeader(uint64_t expected_term, Status before) const;
  [[nodiscard]] std::error_code QueueVotes(bool pre_vote);
  [[nodiscard]] std::error_code QueueAppends();
  [[nodiscard]] std::error_code QueueTransfer(uint64_t term);
  [[nodiscard]] std::error_code CheckQuorum();
  [[nodiscard]] std::error_code ApplyCommitted();
  void ResetElection();

  std::unique_ptr<FollowerReceiver> replica_;
  std::string self_;
  DriverOptions options_;
  Apply apply_;
  std::vector<OutboundRequest> outgoing_;
  std::map<std::string, TimeMs> last_contact_;
  TimeMs now_;
  TimeMs election_deadline_;
  TimeMs heartbeat_deadline_ = 0;
  TimeMs quorum_deadline_ = 0;
  uint64_t applied_;
  uint64_t leader_barrier_ = 0;
  uint64_t random_state_;
  uint64_t transfer_id_ = 0;
  std::optional<Transfer> transfer_;
  std::optional<TimeMs> catchup_deadline_;
  std::error_code stop_error_;
};

}  // namespace quorumkit::braft

#endif
