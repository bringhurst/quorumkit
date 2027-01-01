#ifndef QUORUMKIT_BRAFT_LIVE_REPLICA_HPP
#define QUORUMKIT_BRAFT_LIVE_REPLICA_HPP

#include <optional>

#include "quorumkit/braft/driver.hpp"
#include "quorumkit/braft/rpc_endpoint.hpp"
#include "quorumkit/braft/snapshot_files.hpp"

namespace brpc {
class Authenticator;
}

namespace quorumkit::braft {

// Share RPC, replica workers, and snapshot workers inside one process.
class LiveRuntime final {
 public:
  using ResolvePeer = std::function<std::vector<std::string>(std::string_view group, std::string_view peer_id)>;
  enum class OutboundFamily { kAny, kIPv4, kIPv6 };

  struct Options {
    std::string listen;
    RpcEndpoint::Authorize authorize;
    int rpc_threads = 0;
    std::size_t replica_workers = 1;
    std::size_t snapshot_workers = 1;
    RpcEndpoint::Authorize authorize_cli{};  // Empty keeps the CLI service off.

    // Use a caller-owned server. Leave listen and rpc_threads unset. Start
    // the server after Start returns and before opening the replicas.
    brpc::Server* server = nullptr;

    // Generate credentials for outgoing Raft calls and snapshot reads.
    std::shared_ptr<const brpc::Authenticator> client_authenticator{};

    // Return the current IPv4 or IPv6 endpoints for the full peer ID. Runs
    // on replica workers. An empty result means the peer has no route.
    // Without a resolver, dial the endpoint encoded in the braft peer ID.
    ResolvePeer resolve_peer{};

    // Filter addresses for new Raft and file RPCs. The listener and its
    // replies are unchanged. With a family selected, use IP literals.
    OutboundFamily outbound_family = OutboundFamily::kAny;

    // Zero saves incoming appends on the replica worker. A positive count
    // assigns each replica a storage worker for those term and log writes.
    // Custom stores must support calls on either thread, one at a time.
    std::size_t append_workers = 0;
  };

  [[nodiscard]] static std::shared_ptr<LiveRuntime> Start(Options options, std::error_code& ec);
  ~LiveRuntime();

  [[nodiscard]] std::string Address() const;
  [[nodiscard]] bool CliEnabled() const;
  [[nodiscard]] std::error_code ExportSnapshot(const PublishedSnapshot& snapshot, std::string_view address,
                                               SnapshotExport& offer,
                                               std::shared_ptr<const SnapshotRateLimit> rate_limit = {});
  [[nodiscard]] std::error_code ExportSnapshot(const SnapshotManifest& manifest, SnapshotFiles::OpenPayload open,
                                               std::string_view address, SnapshotExport& offer,
                                               std::shared_ptr<const SnapshotRateLimit> rate_limit = {});

 private:
  friend class LiveReplica;
  struct Impl;
  explicit LiveRuntime(std::unique_ptr<Impl> impl);

  std::unique_ptr<Impl> impl_;
};

// The worker owns the driver and its directory lock. Apply, snapshot load,
// capture, and view callbacks run on that worker. Callbacks must not throw
// or wait for a worker, including through Open or Join.
class LiveReplica final {
 public:
  enum class SnapshotDirection { kSend, kReceive };
  enum class CaptureTrigger { kManual, kPeriodic };
  enum class CaptureOutcome { kSaved, kSkipped, kFailed };

  struct CaptureResult {
    CaptureTrigger trigger;
    CaptureOutcome outcome;
    // The active cut after a save or skip. A failed publication can
    // leave the disk ahead of the driver. Check it on reopen.
    std::optional<raft::LogPosition> cut;
    std::error_code error;
  };

  struct Options {
    FollowerOptions replica;
    DriverOptions driver{};
    SnapshotDownloadOptions download{};
    std::shared_ptr<const SnapshotRateLimit> snapshot_read_limit{};

    // Return a slot on the replica worker or return empty to refuse the transfer.
    // The downloader or RPC completion can release the slot on another thread.
    std::function<std::shared_ptr<const void>(SnapshotDirection)> admit_snapshot{};
    uint32_t snapshot_interval_ms = 0;
    int rpc_timeout_ms = 1000;
    // Timeout for outgoing installs and the retry window for a throttled file chunk.
    int install_timeout_ms = 120000;
    std::size_t max_queued = 1024;
    std::size_t max_queued_rpc_bytes = 128 * 1024 * 1024;  // Request bodies and attachments waiting to run.

    // Remove superseded snapshots on the snapshot worker. Keep this off if
    // snapshot files can be in use outside a SnapshotFiles reader.
    bool prune_snapshots = false;

    // The runtime also needs a CLI authorization policy.
    bool accept_cli = true;

    // Manual and periodic capture need this many entries beyond the last
    // snapshot. Below the threshold, a manual request returns success.
    uint64_t snapshot_min_index_gap = 1;
  };

  struct Callbacks {
    Driver::Apply apply;
    FollowerReceiver::LoadSnapshot load;
    StagedSnapshot::Capture capture;
    std::function<void(const ReplicaView&)> view;
    std::function<void(std::error_code)> failed;

    // Prepare application state after storage recovery and before loading a
    // snapshot or receiving RPCs. The worker holds the directory lock.
    std::function<std::error_code()> prepare{};

    // Report maintenance errors on the replica worker. The driver keeps running.
    std::function<void(std::error_code)> prune_failed{};
    // Called on the owner after every successful pass, including a pass
    // that left an older generation pinned by a reader.
    std::function<void(const SnapshotPrune&)> pruned{};

    // A file transfer failed before the stage was ready. Report the
    // offered cut and local error on the owner before answering the RPC.
    std::function<void(raft::LogPosition, std::error_code)> download_failed{};

    // One result per capture request on the owner, including timers
    // and requests below snapshot_min_index_gap. Copy it before returning.
    std::function<void(const CaptureResult&)> captured{};

    // Observe follower transitions before applying entries from the leader.
    raft::FollowingChanged following_changed{};

    // Finish application work on the replica worker after it drains accepted
    // work and before it releases the stores. Do not wait on the worker.
    std::function<void()> before_close{};

    // Once per timer wakeup on this replica's worker. Both times use the
    // driver's monotonic clock in milliseconds. A packet can move the
    // election deadline after the worker has scheduled this wakeup.
    std::function<void(TimeMs scheduled, TimeMs started)> timer{};

    // For local checkpoints, choose capture or freeze. Freeze runs on the
    // replica worker at the applied index. Return a writer that owns an
    // immutable image. It runs on a snapshot worker and must close every
    // file before returning. Apply and load can run while it writes.
    std::function<std::error_code(uint64_t index, StagedSnapshot::Capture& writer)> freeze{};
  };

  using Command = std::function<void(Driver&, TimeMs)>;
  using Completion = std::function<void(std::error_code)>;

  [[nodiscard]] static std::unique_ptr<LiveReplica> Open(std::shared_ptr<LiveRuntime> runtime, Options options,
                                                         Callbacks callbacks, std::error_code& ec);
  ~LiveReplica();

  // Commands admitted before stop run in order. A false result means the
  // caller still owns its request. Commands can see a failed driver.
  [[nodiscard]] bool Post(Command command);

  // Set local read-only mode even when the request queue is full. Done runs
  // on the worker with the effective mode on success. A false result means
  // the replica is stopping and done will not run.
  [[nodiscard]] bool SetReadOnly(bool read_only, std::function<void(std::error_code, bool)> done = {});

  // Done runs on the worker. Success means the final voter list is applied.
  // An error after admission can leave a change for another leader to finish.
  // A false result means the request was not queued and done will not run.
  [[nodiscard]] bool ChangeVoters(uint64_t expected_term, std::vector<std::string> peers, Completion done);

  // Apply an edit to the voter list on the worker. These use the same
  // completion rules as ChangeVoters.
  [[nodiscard]] bool AddVoter(uint64_t expected_term, std::string peer, Completion done);
  [[nodiscard]] bool RemoveVoter(uint64_t expected_term, std::string peer, Completion done);

  // Capture at the current applied index. Done runs on the replica worker
  // after publication or failure. With freeze, a second save during a write
  // reports operation_in_progress. Stop waits for the writer and done.
  // A false result means done will not run.
  [[nodiscard]] bool SaveSnapshot(Completion done);

  // Done runs after the storage lock is released. It runs on the replica
  // worker unless shutdown has already finished. It must not wait on a worker.
  void RequestStop(std::function<void()> done = {});
  void Join();

 private:
  struct Impl;
  LiveReplica(std::shared_ptr<LiveRuntime> runtime, std::shared_ptr<Impl> impl);

  std::shared_ptr<LiveRuntime> runtime_;
  std::shared_ptr<Impl> impl_;
};

}  // namespace quorumkit::braft

#endif
