#include <braft/raft.h>
#include <gflags/gflags.h>

#include <algorithm>
#include <atomic>
#include <future>
#include <limits>
#include <map>
#include <mutex>
#include <utility>

#include "../peer_endpoint.hpp"
#include "log_flags.hpp"
#include "meta_storage.hpp"
#include "metadata_paths.hpp"
#include "peer_id.hpp"
#include "quorumkit/braft/configuration_record.hpp"
#include "quorumkit/braft/election_timing.hpp"
#include "quorumkit/braft/node_startup.hpp"
#include "services.hpp"
#include "state_machine.hpp"

#ifdef QUORUMKIT_BRAFT_FILE_SYSTEM
#include <braft/file_system_adaptor.h>

#include <typeinfo>
#endif

#ifdef QUORUMKIT_BRAFT_LOG_ENTRIES
#include "log_storage.hpp"
#endif

#ifdef QUORUMKIT_BRAFT_CPP_SNAPSHOTS
#include "snapshot.hpp"
#include "snapshot_throttle.hpp"
#endif

namespace braft {

DEFINE_int32(raft_election_heartbeat_factor, 10, "Raft election to heartbeat interval factor");
DEFINE_int32(raft_max_election_delay_ms, 1000, "Maximum Raft election jitter in milliseconds");
DEFINE_bool(raft_enable_leader_lease, false, "Leader leases are not supported by the Node shim");
DEFINE_int32(raft_do_snapshot_min_index_gap, 1, "Minimum number of newly applied entries before saving a snapshot");

namespace {

namespace compat = quorumkit::braft;
using compat::legacy::LocalPath;
using quorumkit::raft::LogPosition;

thread_local bool in_callback = false;

class CallbackScope {
 public:
  CallbackScope() : previous_(std::exchange(in_callback, true)) {}
  ~CallbackScope() { in_callback = previous_; }

 private:
  bool previous_;
};

class ApplyingEntry {
 public:
  ApplyingEntry(std::atomic<int64_t>& index, uint64_t active) : index_(index) {
    index_.store(static_cast<int64_t>(active), std::memory_order_relaxed);
  }

  ~ApplyingEntry() { index_.store(0, std::memory_order_relaxed); }

  ApplyingEntry(const ApplyingEntry&) = delete;
  ApplyingEntry& operator=(const ApplyingEntry&) = delete;

 private:
  std::atomic<int64_t>& index_;
};

butil::Status ToStatus(std::error_code error) {
  if (error == std::errc::operation_canceled) {
    return {ENODESHUTDOWN, "Node is shut down"};
  }

  return error ? butil::Status(error.value(), "%s", error.message().c_str()) : butil::Status{};
}

void Finish(Closure* done, const butil::Status& status = {}) {
  if (done) {
    CallbackScope callback;
    done->status() = status;
    done->Run();
  }
}

template <typename Options>
bool WitnessRequested(const Options& options) {
  if constexpr (requires { options.witness; }) {
    return options.witness;
  }

  return false;
}

FileSystemAdaptor* CustomSnapshotFileSystem(const NodeOptions& options) {
  auto* fs = options.snapshot_file_system_adaptor ? options.snapshot_file_system_adaptor->get() : nullptr;
#ifdef QUORUMKIT_BRAFT_FILE_SYSTEM
  if (fs && typeid(*fs) == typeid(PosixFileSystemAdaptor)) {
    return nullptr;
  }
#endif

  return fs;
}

std::optional<compat::ElectionTiming> Timing(int timeout_ms) {
  return compat::ResolveElectionTiming(timeout_ms, FLAGS_raft_election_heartbeat_factor,
                                       FLAGS_raft_max_election_delay_ms);
}

std::vector<std::string> Names(const Configuration& voters) {
  std::vector<std::string> names;
  names.reserve(voters.size());
  for (const auto& peer : voters) {
    names.push_back(peer.to_string());
  }

  return names;
}

bool DecodeVoters(std::span<const std::string> names, std::vector<PeerId>& voters) {
  for (const auto& name : names) {
    const auto peer = compat::legacy::DecodePeerId(name);
    if (!peer) {
      return false;
    }

    voters.push_back(*peer);
  }

  return true;
}

}  // namespace

class NodeImpl final {
 public:
  NodeImpl(const GroupId& group, const PeerId& peer) : id(group, peer) {}

  int Init(const NodeOptions& options) {
    const auto election = Timing(options.election_timeout_ms);
    const auto segment_bytes = FLAGS_raft_max_segment_size;
    const auto append_entries = FLAGS_raft_max_entries_size;
    const auto append_flights = FLAGS_raft_max_parallel_append_entries_rpc_num;
    const auto append_bytes_target = FLAGS_raft_max_body_size;
    if (machine_ || !options.fsm || !election || options.catchup_timeout_ms < 0 || options.catchup_margin < 0 ||
        options.max_clock_drift_ms < 0 || segment_bytes <= 0 || append_entries <= 0 || append_flights <= 0 ||
        append_bytes_target <= 0) {
      return EINVAL;
    }

    auto local_peer = id.peer_id.to_string();
    if (FLAGS_raft_enable_leader_lease || WitnessRequested(options) ||
        compat::detail::SplitPeerId(local_peer).role != "0") {
      return ENOTSUP;
    }

    const bool custom_log = options.log_storage != nullptr;
#ifndef QUORUMKIT_BRAFT_LOG_ENTRIES
    if (custom_log) {
      return ENOTSUP;
    }
#endif

    const bool snapshots = !options.snapshot_uri.empty();
    auto log = custom_log ? std::optional{std::filesystem::path{}} : LocalPath(options.log_uri);
#ifdef QUORUMKIT_BRAFT_LOG_ENTRIES
    auto log_extension = log ? std::nullopt : compat::legacy::FindLogStorageExtension(options.log_uri);
    if (log_extension) {
      log.emplace();
    }
#endif

    auto metadata = compat::legacy::ParseMetaPaths(options.raft_meta_uri);
    auto meta_extension = metadata ? std::nullopt : compat::legacy::FindMetaStorageExtension(options.raft_meta_uri);
    if (meta_extension) {
      metadata.emplace();
    }

    auto snapshot = snapshots ? LocalPath(options.snapshot_uri) : std::optional{std::filesystem::path{}};
    auto* snapshot_fs = CustomSnapshotFileSystem(options);
#ifdef QUORUMKIT_BRAFT_CPP_SNAPSHOTS
    auto snapshot_extension =
        snapshot ? std::nullopt
                 : compat::legacy::FindStorageExtension(options.snapshot_uri, snapshot_storage_extension(), {"local"});
    if (snapshot_extension && log && !log->empty()) {
      snapshot = compat::legacy::SnapshotStagePath(*log);
    }
#endif
    if (!log || !metadata || !snapshot) {
      return ENOTSUP;
    }

#if defined(QUORUMKIT_BRAFT_CPP_SNAPSHOTS) && defined(QUORUMKIT_BRAFT_FILE_SYSTEM)
    if (snapshot_fs && !snapshot_extension) {
      return ENOTSUP;
    }
#else
    if (snapshot_fs) {
      return ENOTSUP;
    }
#endif

#ifndef QUORUMKIT_BRAFT_CPP_SNAPSHOTS
    if (snapshots) {
      return ENOTSUP;
    }
#endif

    const auto snapshot_ms = static_cast<uint64_t>(std::max(0, options.snapshot_interval_s)) * 1000;
    const auto snapshot_gap = FLAGS_raft_do_snapshot_min_index_gap;
    if (snapshots && (snapshot_ms > std::numeric_limits<uint32_t>::max() || snapshot_gap <= 0)) {
      return EINVAL;
    }

    const auto& address = id.peer_id.addr;
    auto runtime = compat::legacy::FindRuntime(address);
    butil::EndPoint listening;
    if (!runtime || address.ip == butil::IP_ANY || butil::str2endpoint(runtime->Address().c_str(), &listening) != 0 ||
        listening.port != address.port || (listening.ip != butil::IP_ANY && listening.ip != address.ip)) {
      return EADDRNOTAVAIL;
    }

    machine_ = options.fsm;
    if (options.node_owns_fsm) {
      owned_machine_.reset(machine_);
    }

    timing_budget_ms_ = static_cast<int64_t>(election->timeout_ms) + options.max_clock_drift_ms;
    auto timing = compat::DriverOptions{.election_timeout_ms = election->timeout_ms,
                                        .election_jitter_ms = election->jitter_ms,
                                        .heartbeat_ms = election->heartbeat_ms,
                                        .max_entries_per_append = static_cast<std::size_t>(append_entries),
                                        .append_bytes_target = static_cast<std::size_t>(append_bytes_target),
                                        .voter_catchup_timeout_ms = static_cast<uint32_t>(options.catchup_timeout_ms),
                                        .renew_voter_catchup = true,
                                        .voter_catchup_margin = static_cast<uint32_t>(options.catchup_margin),
                                        .max_append_flights = static_cast<std::size_t>(append_flights),
                                        .max_pending_append_entries = static_cast<std::size_t>(append_entries),
                                        .record_initial_voters = true};

    compat::LiveReplica::Callbacks callbacks{
        .apply = [this](auto index, const auto& entry) { return ApplyEntry(index, entry); },
        .load = {},
        .capture = {},
        .view = [this](const auto& view) { Publish(view); },
        .failed = [this](auto error) { Fail(error); },
        .following_changed = [this](const auto& leader) { ObserveFollowing(leader); },
        .before_close = [this] { FinishShutdown(); }};
    if (auto* startup = dynamic_cast<compat::NodeStartup*>(machine_)) {
      callbacks.prepare = [startup] {
        CallbackScope callback;
        return startup->PrepareApplication();
      };
    }

#ifdef QUORUMKIT_BRAFT_CPP_SNAPSHOTS
    if (snapshot_extension) {
      compat::legacy::ExportImage export_image;
#ifdef QUORUMKIT_BRAFT_FILE_READER
      if (snapshot_fs) {
        const auto sender = butil::endpoint2str(address);
        const auto rate =
            options.snapshot_throttle ? compat::legacy::MakeSnapshotRateLimit(*options.snapshot_throttle) : nullptr;
        export_image = [runtime = std::weak_ptr(runtime), address = std::string(sender.c_str()), rate](
                           const auto& manifest, auto opener, auto& offer) {
          auto listener = runtime.lock();
          return listener ? listener->ExportSnapshot(manifest, std::move(opener), address, offer, rate)
                          : std::make_error_code(std::errc::operation_canceled);
        };
      }
#endif
      timing.snapshot_backend = compat::legacy::MakeSnapshotBackend(
          std::move(*snapshot_extension),
          [this](auto& writer, const auto& manifest) {
            CallbackScope callback;
            return compat::legacy::SaveSnapshot(*machine_, writer, manifest);
          },
          [this](auto& reader, const auto& metadata) {
            return RestoreSnapshot(static_cast<int64_t>(metadata.position.index), metadata.voters.peers,
                                   metadata.voters.old_peers.empty(), [&] {
                                     const int status = machine_->on_snapshot_load(&reader);
                                     return status < 0 ? std::make_error_code(std::errc::io_error)
                                                       : std::error_code(status, std::generic_category());
                                   });
          },
          {.file_system = snapshot_fs,
           .throttle = options.snapshot_throttle ? options.snapshot_throttle->get() : nullptr,
           .export_image = std::move(export_image)});
    } else if (snapshots) {
      callbacks.load = [this](const auto& directory, const auto& manifest) {
        return RestoreSnapshot(manifest.index, manifest.peers, manifest.old_peers.empty(),
                               [&] { return compat::legacy::LoadSnapshot(*machine_, directory, manifest); });
      };
      callbacks.capture = [this](const auto& directory, auto& files) {
        CallbackScope callback;
        return compat::legacy::SaveSnapshot(*machine_, directory, files);
      };
    }
#endif

    compat::FollowerOptions storage{.data_directory = {},
                                    .group_id = id.group_id,
                                    .local_peer = std::move(local_peer),
                                    .snapshot_voters = {.peers = Names(options.initial_conf), .old_peers = {}}};
    storage.log_options.segment_bytes = static_cast<std::size_t>(segment_bytes);
    const auto key = id.group_id + "_" + std::to_string(id.peer_id.idx);
    if (meta_extension) {
      storage.open_hard_state = [ext = std::move(*meta_extension), key](auto& ec) {
        return compat::legacy::OpenLegacyMeta(ext, key, ec);
      };
    } else if (metadata->uses_leveldb) {
      storage.merged_meta_key = key;
    } else if (!log->empty()) {
      storage.data_directory = compat::legacy::StandardStorageRoot(*log, metadata->primary, *snapshot);
    }

    if (storage.data_directory.empty()) {
      storage.storage_directories = compat::StorageDirectories{.log = std::move(*log),
                                                               .raft_meta = std::move(metadata->primary),
                                                               .snapshot = std::move(*snapshot),
                                                               .merged_raft_meta = std::move(metadata->mixed_db)};
    }

#ifdef QUORUMKIT_BRAFT_LOG_ENTRIES
    if (custom_log) {
      auto log_handle = options.node_owns_log_storage ? std::shared_ptr<LogStorage>(options.log_storage)
                                                      : std::shared_ptr<LogStorage>(options.log_storage, [](auto*) {});
      storage.open_log = [log_handle = std::move(log_handle),
                          max_bytes = storage.log_options.max_entry_bytes](auto& ec) mutable {
        return compat::legacy::OpenLegacyLog(std::move(log_handle), max_bytes, ec);
      };
    } else if (log_extension) {
      storage.open_log = [ext = std::move(*log_extension), max_bytes = storage.log_options.max_entry_bytes](auto& ec) {
        return compat::legacy::OpenLegacyLog(ext, max_bytes, ec);
      };
    }
#endif

    const bool local_snapshots = snapshots && !timing.snapshot_backend;
    auto live = compat::LiveReplica::Options{
        .replica = std::move(storage),
        .driver = std::move(timing),
        .download = {.reuse_local_files = local_snapshots && options.filter_before_copy_remote},
        .snapshot_interval_ms = snapshots ? static_cast<uint32_t>(snapshot_ms) : 0,
        .prune_snapshots = local_snapshots,
        .accept_cli = !options.disable_cli,
        .snapshot_min_index_gap = snapshots ? static_cast<uint64_t>(snapshot_gap) : 1};
#ifdef QUORUMKIT_BRAFT_CPP_SNAPSHOTS
    if (snapshots && options.snapshot_throttle) {
      compat::legacy::SetSnapshotThrottle(*options.snapshot_throttle, live);
    }
#endif

    snapshot_enabled_ = snapshots;
    std::error_code error;
    replica_ = compat::LiveReplica::Open(std::move(runtime), std::move(live), std::move(callbacks), error);
    replica.store(replica_.get(), std::memory_order_release);
    return error.value();
  }

  void Submit(const Task& task) {
    if (!task.data || task.expected_term < -1) {
      Finish(task.done, {EINVAL, "Invalid apply task"});
      return;
    }

    auto* open = replica.load(std::memory_order_acquire);
    if (!open) {
      Finish(task.done, {ENODESHUTDOWN, "Node is not open"});
      return;
    }

    auto payload = task.data->to_string();
    task.data->clear();
    const bool queued = open->Post([this, payload = std::move(payload), expected = task.expected_term,
                                    done = task.done](compat::Driver& driver, compat::TimeMs now) {
      compat::ReplicaView view;
      if (auto error = driver.GetView(view)) {
        Finish(done, ToStatus(error));
        return;
      }

      const auto term = view.status.hard_state.term;
      const auto required = expected == -1 ? term : static_cast<uint64_t>(expected);
      bool appended = false;
      LogPosition position;
      const auto error = driver.Submit(now, required, payload, position, [&](auto durable) {
        appended = true;
        if (done) {
          pending_.emplace(durable.index, Proposal{durable.term, done});
        }
      });
      if (!appended) {
        if (view.read_only && error == std::errc::read_only_file_system) {
          Finish(done, {EREADONLY, "Node is read-only"});
        } else {
          Finish(done, ToStatus(error));
        }
      }
    });
    if (!queued) {
      Finish(task.done, {EBUSY, "Node is stopping or its queue is full"});
    }
  }

  template <typename Change>
  void ChangeVoters(Change change, Closure* done) {
    auto* open = replica.load(std::memory_order_acquire);
    if (!open) {
      Finish(done, {ENODESHUTDOWN, "Node is not open"});
      return;
    }

    const auto status = Status();
    if (status.state != STATE_LEADER) {
      Finish(done, {EPERM, "Node is not the leader"});
      return;
    }

    const auto complete = [done](std::error_code error) {
      if (error == std::errc::timed_out) {
        Finish(done, {ECATCHUP, "Peer failed to catch up"});
        return;
      }

      Finish(done, ToStatus(error));
    };

    if (!change(*open, static_cast<uint64_t>(status.term), complete)) {
      Finish(done, {EBUSY, "Node is stopping or its queue is full"});
    }
  }

  void Snapshot(Closure* done) {
    auto* open = replica.load(std::memory_order_acquire);
    if (!open) {
      Finish(done, {ENODESHUTDOWN, "Node is not open"});
      return;
    }

    if (!snapshot_enabled_) {
      Finish(done, {ENOTSUP, "Snapshots are off"});
      return;
    }

    if (!open->SaveSnapshot([done](auto error) { Finish(done, ToStatus(error)); })) {
      Finish(done, {EBUSY, "Node is stopping or its queue is full"});
    }
  }

  void Shutdown(Closure* done) {
    auto* open = replica.load(std::memory_order_acquire);
    if (!open) {
      Finish(done);
      return;
    }

    {
      std::scoped_lock lock(view_mutex_);
      if (state_ != STATE_SHUTDOWN) {
        state_ = STATE_SHUTTING;
      }
    }

    open->RequestStop([done] {
      CallbackScope callback;
      Finish(done);
    });
  }

  void Join() {
    if (auto* open = replica.load(std::memory_order_acquire)) {
      stopped_future_.wait();
      open->Join();
    }
  }

  NodeStatus Status() const {
    std::scoped_lock lock(view_mutex_);
    NodeStatus status;
    status.state = state_;
    status.peer_id = id.peer_id;
    status.applying_index = applying_index_.load(std::memory_order_relaxed);
    if (view_) {
      const auto& view = *view_;
      status.term = static_cast<int64_t>(view.status.hard_state.term);
      // The view is published after the event. A callback can already be
      // applying an entry from a newer commit.
      status.committed_index = std::max(static_cast<int64_t>(view.committed), status.applying_index);
      status.known_applied_index = static_cast<int64_t>(view.applied);
      status.readonly = view.read_only;
      status.first_index = static_cast<int64_t>(view.snapshot.index + 1);
      status.last_index = std::max(static_cast<int64_t>(view.status.last_log.index), status.applying_index);
      status.disk_index = status.last_index;
      if (view.known_leader) {
        status.leader_id = compat::legacy::DecodePeerId(*view.known_leader).value_or(PeerId{});
      }

      if (state_ == STATE_LEADER || state_ == STATE_TRANSFERRING) {
        if (status.last_index > status.committed_index) {
          status.pending_index = status.committed_index + 1;
          status.pending_queue_size = status.last_index - status.committed_index;
        }

        constexpr auto max_index = static_cast<uint64_t>(std::numeric_limits<int64_t>::max());
        for (const auto& progress : view.replication) {
          const auto peer = compat::legacy::DecodePeerId(progress.peer);
          if (!peer) {
            continue;
          }

          auto& followers = std::ranges::find(view.voters.peers, progress.peer) != view.voters.peers.end()
                                ? status.stable_followers
                                : status.unstable_followers;
          auto& replication = followers[*peer];
          replication.valid = true;
          replication.installing_snapshot = progress.installing_snapshot;
          replication.consecutive_error_times = progress.consecutive_errors;
          replication.last_rpc_send_timestamp =
              static_cast<int64_t>(std::min(max_index, progress.last_append_send_ms.value_or(0)));
          replication.next_index =
              static_cast<int64_t>(std::min(max_index, progress.next_index + progress.append_entries));
          replication.flying_append_entries_size = static_cast<int64_t>(progress.append_entries);
          replication.readonly_index = static_cast<int64_t>(std::min(max_index, progress.read_only_from.value_or(0)));
        }
      }
    }

    return status;
  }

  butil::Status ListPeers(std::vector<PeerId>& voters) const {
    std::scoped_lock lock(view_mutex_);
    if (state_ != STATE_LEADER || !view_) {
      return {EPERM, "Node is not the leader"};
    }

    std::vector<PeerId> decoded;
    if (!DecodeVoters(view_->voters.peers, decoded)) {
      return {EINVAL, "Cannot decode voter list"};
    }

    voters = std::move(decoded);
    return {};
  }

  butil::Status Run(std::function<butil::Status(compat::Driver&, compat::TimeMs)> command) {
    if (in_callback) {
      return {EDEADLK, "Cannot wait in a replica callback"};
    }

    auto* open = replica.load(std::memory_order_acquire);
    if (!open) {
      return {ENODESHUTDOWN, "Node is not open"};
    }

    auto done = std::make_shared<std::promise<butil::Status>>();
    auto result = done->get_future();
    if (!open->Post([done = std::move(done), command = std::move(command)](auto& driver, auto now) {
          done->set_value(command(driver, now));
        })) {
      return {EBUSY, "Node is stopping or its queue is full"};
    }

    return result.get();
  }

  void SetReadOnly(bool read_only) {
    auto* open = replica.load(std::memory_order_acquire);
    if (!open || in_callback) {
      return;
    }

    auto done = std::make_shared<std::promise<void>>();
    auto result = done->get_future();
    if (open->SetReadOnly(read_only, [this, done = std::move(done)](auto error, bool effective) {
          if (!error) {
            std::scoped_lock lock(view_mutex_);
            if (view_) {
              view_->read_only = effective;
            }
          }

          done->set_value();
        })) {
      result.wait();
    }
  }

  butil::Status ResetElectionTimeout(int timeout_ms, std::optional<int> drift_ms, bool campaign = false) {
    const auto election = Timing(timeout_ms);
    if (!election || (drift_ms && *drift_ms < 0)) {
      return {EINVAL, "Invalid election timing"};
    }

    return Run([this, election = *election, drift_ms, campaign](auto& driver, auto now) -> butil::Status {
      if (!drift_ms && election.timeout_ms > timing_budget_ms_) {
        return {EINVAL, "Election timeout exceeds the timing budget"};
      }

      const auto [timeout, jitter, heartbeat] = election;
      const auto error = campaign ? driver.ScheduleCampaign(now, timeout, jitter, heartbeat)
                                  : driver.SetElectionTiming(now, timeout, jitter, heartbeat);
      if (error) {
        return ToStatus(error);
      }

      if (drift_ms) {
        timing_budget_ms_ = static_cast<int64_t>(timeout) + *drift_ms;
      }

      return {};
    });
  }

  const NodeId id;

 private:
  struct FollowedLeader {
    PeerId peer;
    int64_t term;
  };

  struct Proposal {
    uint64_t term;
    Closure* done;
  };

#ifdef QUORUMKIT_BRAFT_CPP_SNAPSHOTS
  template <typename Load>
  std::error_code RestoreSnapshot(int64_t index, std::span<const std::string> peers, bool stable, Load load) {
    std::vector<PeerId> voters;
    if (stable && !DecodeVoters(peers, voters)) {
      return std::make_error_code(std::errc::illegal_byte_sequence);
    }

    CallbackScope callback;
    EndLeadership({EPERM, "Node is restoring a snapshot"});
    if (auto error = load()) {
      return error;
    }

    if (stable) {
      machine_->on_configuration_committed(Configuration(voters), index);
    }

    return {};
  }
#endif

  std::error_code ApplyEntry(uint64_t index, const compat::StoredLogRecord& entry) {
    CallbackScope callback;
    const ApplyingEntry applying(applying_index_, index);

    if (entry.type == compat::EntryType::kConfiguration) {
      quorumkit::raft::VoterConfiguration voters;
      if (auto error = compat::DecodeConfiguration(entry.payload, voters)) {
        return error;
      }

      if (voters.old_peers.empty()) {
        std::vector<PeerId> decoded;
        if (!DecodeVoters(voters.peers, decoded)) {
          return std::make_error_code(std::errc::illegal_byte_sequence);
        }

        machine_->on_configuration_committed(Configuration(decoded), static_cast<int64_t>(index));
      }

      return {};
    }

    if (entry.type != compat::EntryType::kData) {
      return {};
    }

    butil::IOBuf data;
    if (data.append(entry.payload) != 0) {
      return std::make_error_code(std::errc::not_enough_memory);
    }

    const auto term = static_cast<uint64_t>(entry.term);
    Closure* done = nullptr;
    if (auto local = pending_.extract(index); local) {
      const auto& proposal = local.mapped();
      if (proposal.term != term) {
        Finish(proposal.done, {EPERM, "Proposal was replaced"});
      } else {
        done = proposal.done;
      }
    }

    const auto applied = compat::legacy::ApplyOne(*machine_, {.term = term, .index = index}, data, done);
    if (!applied.gave_closure_to_application) {
      Finish(done, applied.status);
    }

    if (!applied.status.ok()) {
      apply_error_ = applied.status;
      return std::make_error_code(std::errc::io_error);
    }

    return {};
  }

  void Publish(const compat::ReplicaView& view) {
    CallbackScope callback;
    {
      std::scoped_lock lock(view_mutex_);
      if (state_ == STATE_SHUTTING) {
        return;
      }

      view_ = view;
      switch (view.status.role) {
        case QUORUMKIT_RAFT_LEADER:
          state_ = view.transferring ? STATE_TRANSFERRING : STATE_LEADER;
          break;
        case QUORUMKIT_RAFT_CANDIDATE:
          state_ = STATE_CANDIDATE;
          break;
        default:
          state_ = STATE_FOLLOWER;
          break;
      }
    }

    const auto term = view.leader_ready ? view.status.hard_state.term : 0;
    if (term != leader_term_) {
      EndLeadership({EPERM, "Node lost leadership"});
      leader_term_ = term;
      if (leader_term_) {
        machine_->on_leader_start(static_cast<int64_t>(leader_term_));
      }
    }
  }

  void ObserveFollowing(const std::optional<quorumkit::raft::Following>& leader) {
    CallbackScope callback;
    if (!leader) {
      EndFollowing({EPERM, "Node no longer follows the leader"});
      return;
    }

    {
      std::scoped_lock lock(view_mutex_);
      if (state_ != STATE_SHUTTING) {
        state_ = STATE_FOLLOWER;
      }
    }

    const butil::Status status{ENEWLEADER, "Node follows a new leader"};
    EndLeadership(status);
    EndFollowing(status);
    if (const auto peer = compat::legacy::DecodePeerId(leader->peer)) {
      followed_ = FollowedLeader{.peer = *peer, .term = static_cast<int64_t>(leader->term)};
      const LeaderChangeContext context(followed_->peer, followed_->term, status);
      machine_->on_start_following(context);
    }
  }

  void EndFollowing(const butil::Status& status) {
    if (const auto old = std::exchange(followed_, std::nullopt)) {
      const LeaderChangeContext context(old->peer, old->term, status);
      machine_->on_stop_following(context);
    }
  }

  void Fail(std::error_code error) {
    CallbackScope callback;
    {
      std::scoped_lock lock(view_mutex_);
      if (state_ != STATE_SHUTTING) {
        state_ = STATE_ERROR;
      }
      view_.reset();
    }

    const auto status = apply_error_.ok() ? ToStatus(error) : apply_error_;
    EndLeadership(status);
    EndFollowing(status);
    Error failure;
    failure.set_type(apply_error_.ok() ? ERROR_TYPE_LOG : ERROR_TYPE_STATE_MACHINE);
    failure.status() = status;
    machine_->on_error(failure);
  }

  void FinishShutdown() {
    CallbackScope callback;
    {
      std::scoped_lock lock(view_mutex_);
      state_ = STATE_SHUTDOWN;
      view_.reset();
    }

    const butil::Status status{ENODESHUTDOWN, "Node is shut down"};
    EndLeadership(status);
    EndFollowing(status);
    machine_->on_shutdown();
    stopped_.set_value();
  }

  void EndLeadership(const butil::Status& status) {
    if (std::exchange(leader_term_, 0) != 0) {
      machine_->on_leader_stop(status);
    }

    auto pending = std::exchange(pending_, {});
    for (const auto& [index, proposal] : pending) {
      Finish(proposal.done, status);
    }
  }

  StateMachine* machine_ = nullptr;
  std::unique_ptr<StateMachine> owned_machine_;
  std::unique_ptr<compat::LiveReplica> replica_;
  bool snapshot_enabled_ = false;
  int64_t timing_budget_ms_ = 0;
  std::atomic<compat::LiveReplica*> replica{nullptr};
  std::promise<void> stopped_;
  std::shared_future<void> stopped_future_ = stopped_.get_future();

  std::atomic<int64_t> applying_index_{0};
  mutable std::mutex view_mutex_;
  std::optional<compat::ReplicaView> view_;
  State state_ = STATE_UNINITIALIZED;

  uint64_t leader_term_ = 0;
  std::optional<FollowedLeader> followed_;
  std::map<uint64_t, Proposal> pending_;
  butil::Status apply_error_;
};

Node::Node(const GroupId& group, const PeerId& peer) : _impl(new NodeImpl(group, peer)) {}

Node::~Node() {
  shutdown(nullptr);
  join();
  delete _impl;
}

int Node::init(const NodeOptions& options) { return _impl->Init(options); }

void Node::shutdown(Closure* done) { _impl->Shutdown(done); }

void Node::join() { _impl->Join(); }

NodeId Node::node_id() { return _impl->id; }

PeerId Node::leader_id() { return _impl->Status().leader_id; }

bool Node::is_leader() { return _impl->Status().state == STATE_LEADER; }

void Node::get_status(NodeStatus* status) {
  if (status) {
    *status = _impl->Status();
  }
}

void Node::apply(const Task& task) { _impl->Submit(task); }

butil::Status Node::list_peers(std::vector<PeerId>* peers) { return _impl->ListPeers(*peers); }

void Node::snapshot(Closure* done) { _impl->Snapshot(done); }

void Node::change_peers(const Configuration& voters, Closure* done) {
  _impl->ChangeVoters(
      [&](auto& replica, auto term, auto callback) { return replica.ChangeVoters(term, Names(voters), callback); },
      done);
}

butil::Status Node::reset_peers(const Configuration&) { return {ENOTSUP, "Forced voter reset is not supported"}; }

void Node::add_peer(const PeerId& voter, Closure* done) {
  _impl->ChangeVoters(
      [&](auto& replica, auto term, auto callback) { return replica.AddVoter(term, voter.to_string(), callback); },
      done);
}

void Node::remove_peer(const PeerId& voter, Closure* done) {
  _impl->ChangeVoters(
      [&](auto& replica, auto term, auto callback) { return replica.RemoveVoter(term, voter.to_string(), callback); },
      done);
}

butil::Status Node::vote(int timeout_ms) { return _impl->ResetElectionTimeout(timeout_ms, std::nullopt, true); }

butil::Status Node::reset_election_timeout_ms(int timeout_ms) {
  return _impl->ResetElectionTimeout(timeout_ms, std::nullopt);
}

void Node::reset_election_timeout_ms(int timeout_ms, int drift_ms) {
  (void)_impl->ResetElectionTimeout(timeout_ms, drift_ms);
}

bool Node::is_leader_lease_valid() { return false; }

void Node::enter_readonly_mode() { _impl->SetReadOnly(true); }

void Node::leave_readonly_mode() { _impl->SetReadOnly(false); }

bool Node::readonly() { return _impl->Status().readonly; }

void Node::get_leader_lease_status(LeaderLeaseStatus* status) { *status = LeaderLeaseStatus{}; }

int Node::transfer_leadership_to(const PeerId& peer) {
  auto target = peer.is_empty() ? std::optional<std::string>{} : std::optional{peer.to_string()};
  const auto status = _impl->Run([target = std::move(target)](auto& driver, auto now) {
    quorumkit::raft::Status replica;
    if (auto error = driver.GetStatus(replica)) {
      return ToStatus(error);
    }

    return ToStatus(driver.TransferLeadership(now, replica.hard_state.term, target));
  });
  return status.ok() ? 0 : -1;
}

butil::Status Node::read_committed_user_log(int64_t index, UserLog* log) {
  if (index <= 0 || !log) {
    return {EINVAL, "Invalid log read"};
  }

  return _impl->Run([index, log](auto& driver, auto) -> butil::Status {
    std::optional<quorumkit::raft::AppliedData> data;
    const auto error = driver.ReadAppliedData(static_cast<uint64_t>(index), data);
    if (error == std::errc::result_out_of_range) {
      return {ELOGDELETED, "Log index was compacted"};
    }

    if (error) {
      return ToStatus(error);
    }

    if (!data) {
      return {ENOMOREUSERLOG, "No applied data at or after this index"};
    }

    butil::IOBuf payload;
    if (payload.append(data->data) != 0) {
      return {ENOMEM, "Cannot copy log entry"};
    }

    log->set_log_index(static_cast<int64_t>(data->position.index));
    log->set_log_data(payload);
    return {};
  });
}

}  // namespace braft
