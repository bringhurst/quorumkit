#include <algorithm>
#include <utility>

#include "live_internal.hpp"
#include "peer_endpoint.hpp"
#include "snapshot_payload.hpp"
#include "storage/segment_storage.hpp"

namespace quorumkit::braft {

namespace {

std::error_code Invalid() { return std::make_error_code(std::errc::invalid_argument); }

std::error_code Busy() { return std::make_error_code(std::errc::no_buffer_space); }

std::error_code Canceled() { return std::make_error_code(std::errc::operation_canceled); }

}  // namespace

bool LiveReplica::Impl::Enqueue(Event event, bool completion, std::size_t rpc_bytes) {
  std::scoped_lock lock(ingress);

  // A reply frees an outstanding request. Dropping it when the queue
  // fills could leave the driver waiting for that request forever.
  if (!accepting || closing || (!completion && queued >= options.max_queued) ||
      rpc_bytes > options.max_queued_rpc_bytes - queued_rpc_bytes) {
    return false;
  }

  worker.Post([weak = weak_from_this(), event = std::move(event), rpc_bytes] {
    if (auto self = weak.lock()) {
      {
        std::scoped_lock lock(self->ingress);
        --self->queued;
        self->queued_rpc_bytes -= rpc_bytes;
      }

      event(*self);
      self->AfterEvent();
    }
  });

  ++queued;
  queued_rpc_bytes += rpc_bytes;
  return true;
}

RpcEndpoint::Lease LiveReplica::Impl::ReserveRoute(std::error_code& ec) {
  RpcEndpoint::LookupLeader lookup;
  if (cli_enabled) {
    lookup = [weak = weak_from_this()]() -> std::optional<std::string> {
      if (auto self = weak.lock()) {
        std::scoped_lock lock(self->ingress);
        if (self->accepting && !self->closing) {
          return self->known_leader;
        }
      }

      return std::nullopt;
    };
  }

  return endpoint.Register(
      options.replica.group_id, options.replica.local_peer,
      [weak = weak_from_this()](auto method, auto packet, auto reply) {
        const auto self = weak.lock();
        if (!self) {
          reply(Canceled(), {});
          return;
        }

        const auto bytes = packet.body.size() + packet.attachment.size();
        if (!self->Enqueue([method, packet = std::move(packet),
                            reply](Impl& state) mutable { state.Receive(method, packet, std::move(reply)); },
                           false, bytes)) {
          reply(Busy(), {});
        }
      },
      ec, std::move(lookup), cli_enabled, options.driver.AppendLimits());
}

std::error_code LiveReplica::Impl::Open() {
  // Keep the factories in the open call. An owned log must close with
  // the driver, before stop callbacks run or Join returns.
  auto replica = options.replica;
  options.replica.open_log = {};
  options.replica.open_hard_state = {};

  const auto legacy_address = detail::PeerEndpoint(replica.local_peer);
  const auto& advertised = options.driver.snapshot_address;
  const std::string address = advertised.empty() ? std::string(legacy_address) : advertised;
  if ((!resolve_peer && legacy_address.empty()) ||
      (!advertised.empty() && detail::NormalizeIpEndpoint(advertised).empty())) {
    return Invalid();
  }

  const auto paths = detail::StoragePaths(replica);
  const bool backend = bool(options.driver.snapshot_backend);
  if (!paths.snapshot.empty() && !options.driver.start_snapshot_reader && address.empty()) {
    return Invalid();
  }

  if ((paths.snapshot.empty() && (backend || callbacks.load || callbacks.capture || options.prune_snapshots ||
                                  options.snapshot_interval_ms != 0 || options.driver.start_snapshot_reader)) ||
      (backend &&
       (callbacks.load || callbacks.capture || options.prune_snapshots || options.driver.start_snapshot_reader))) {
    return Invalid();
  }

  std::error_code ec;
  auto registration = ReserveRoute(ec);
  if (!registration) {
    return ec;
  }

  std::vector<detail::File> storage_locks;
  if (auto ec = detail::PrepareStorage(replica, paths, storage_locks, backend)) {
    return ec;
  }

  if (!paths.snapshot.empty()) {
    if (auto ec = detail::RemoveAbandonedSnapshots(paths.snapshot)) {
      return ec;
    }

    if (!backend && !options.driver.start_snapshot_reader) {
      options.driver.start_snapshot_reader = [this, address](const auto& snapshot, auto& reader) {
        return endpoint.Export(snapshot, address, reader, options.snapshot_read_limit);
      };
    }

    if (resolve_peer && !options.driver.authorize_snapshot_source) {
      options.driver.authorize_snapshot_source = [this](auto group, auto sender, auto source) {
        const auto endpoint = detail::NormalizeIpEndpoint(std::string(source));
        return !endpoint.empty() && std::ranges::any_of(resolve_peer(group, sender), [&](const auto& address) {
          return detail::NormalizeIpEndpoint(address) == endpoint;
        });
      };
    }
  }

  const Driver::StartupCallbacks startup{
      .prepare = callbacks.prepare, .load = callbacks.load, .following_changed = callbacks.following_changed};
  auto opened = Driver::Open(std::move(replica), options.driver, detail::LiveNow(), callbacks.apply, ec, &startup);
  if (!opened) {
    return ec;
  }

  directory_locks = std::move(storage_locks);
  driver = std::move(opened);
  route = std::move(registration);
  if (options.snapshot_interval_ms != 0 && (callbacks.capture || backend)) {
    snapshot_due = detail::LiveNow() + options.snapshot_interval_ms;
  }

  {
    std::scoped_lock lock(ingress);
    accepting = true;
  }

  AfterEvent();
  return {};
}

void LiveReplica::Impl::QueuePrune(uint64_t index) {
  if (!options.prune_snapshots || stop_pending || failed) {
    return;
  }

  // A second publication can overtake a directory scan. One worker
  // owns the whole directory. Merge later requests into the next pass.
  prune_requested = std::max(prune_requested, index);
  if (pruning || prune_retry || prune_requested <= prune_completed) {
    return;
  }

  pruning = true;
  index = prune_requested;
  downloads.Post([weak = weak_from_this(), directory = detail::StoragePaths(options.replica).snapshot, index] {
    SnapshotPrune pass;
    const auto error = PruneSnapshots(directory, static_cast<int64_t>(index), &pass);
    if (auto self = weak.lock()) {
      self->worker.Post([weak, index, error, pass] {
        if (auto state = weak.lock()) {
          state->FinishPrune(index, error, pass);
        }
      });
    }
  });
}

void LiveReplica::Impl::FinishPrune(uint64_t index, std::error_code error, const SnapshotPrune& pass) {
  pruning = false;
  if (stop_pending) {
    MaybeFinishStop();
    return;
  }

  ReplicaView view;
  if (driver->GetView(view)) {
    return;
  }
  if (!error && callbacks.pruned) {
    callbacks.pruned(pass);
  }
  if (error && view.snapshot.index == index && callbacks.prune_failed) {
    callbacks.prune_failed(error);
  }

  if (!error && pass.busy_generations == 0) {
    prune_completed = index;
  } else if (view.snapshot.index == index) {
    // A reader can outlive the last capture. Retry on a quiet voter
    // without making a stuck reader or a disk error spin the worker.
    prune_retry = true;
    worker.Post(
        [weak = weak_from_this()] {
          if (auto self = weak.lock()) {
            self->prune_retry = false;
            self->QueuePrune(self->prune_requested);
          }
        },
        detail::LiveNow() + 1000);
  }

  QueuePrune(view.snapshot.index);
}

void LiveReplica::Impl::AfterEvent() {
  ReplicaView view;
  if (auto ec = driver->GetView(view)) {
    if (cli_enabled) {
      std::scoped_lock lock(ingress);
      known_leader.reset();
    }

    if (!failed) {
      failed = true;
      route.reset();
      download_stop.request_stop();
      if (callbacks.failed) {
        callbacks.failed(ec);
      }

      FinishVoterChange(ec);
    }
    return;
  }

  if (cli_enabled) {
    std::scoped_lock lock(ingress);
    known_leader = view.known_leader;
  }

  if (callbacks.view) {
    callbacks.view(view);
  }

  ObserveVoterChange(view);

  for (auto& request : driver->TakeRequests()) {
    Send(std::move(request));
  }

  QueuePrune(view.snapshot.index);

  auto due = driver->NextDeadline();
  if (due && snapshot_due) {
    due = std::min(*due, *snapshot_due);
  }

  if (!due || (timer && *timer <= *due)) {
    return;
  }

  timer = due;
  worker.Post(
      [weak = weak_from_this(), due] {
        if (const auto self = weak.lock(); self && !self->stop_pending && self->timer == due) {
          self->timer.reset();
          self->Tick(*due);
        }
      },
      *due);
}

void LiveReplica::Impl::ReportCapture(CaptureTrigger trigger, std::error_code error, bool skipped) {
  if (!callbacks.captured) {
    return;
  }

  // Read the cut after the log edit. A failed publication can leave a
  // new image on disk before the driver has moved its first index.
  ReplicaView view;
  if (!error) {
    error = driver->GetView(view);
  }
  if (error) {
    callbacks.captured({trigger, CaptureOutcome::kFailed, std::nullopt, error});
    return;
  }

  const auto outcome = skipped ? CaptureOutcome::kSkipped : CaptureOutcome::kSaved;
  callbacks.captured({trigger, outcome, view.snapshot, {}});
}

std::error_code LiveReplica::Impl::SaveSnapshot(TimeMs now, CaptureTrigger trigger) {
  ReplicaView view;
  auto error = callbacks.capture || options.driver.snapshot_backend ? driver->GetView(view) : Invalid();
  const bool skipped = !error && view.applied - view.snapshot.index < options.snapshot_min_index_gap;
  if (!error && !skipped) {
    error = driver->SaveSnapshot(now, callbacks.capture);
  }

  ReportCapture(trigger, error, skipped);
  return error;
}

void LiveReplica::Impl::Tick(TimeMs scheduled) {
  const auto now = detail::LiveNow();
  (void)driver->Tick(now);

  // Report the time the worker started this event. Saving a vote during
  // the tick can take much longer than the wait for a worker.
  if (callbacks.timer) {
    callbacks.timer(scheduled, now);
  }

  if (snapshot_due && now >= *snapshot_due) {
    snapshot_due = now + options.snapshot_interval_ms;
    (void)SaveSnapshot(now, CaptureTrigger::kPeriodic);
  }

  AfterEvent();
}

void LiveReplica::Impl::RequestStop(std::function<void()> done) {
  std::unique_lock lock(ingress);
  if (stop_complete) {
    lock.unlock();
    if (done) {
      done();
    }
    return;
  }

  if (done) {
    stop_callbacks.push_back(std::move(done));
  }

  if (closing) {
    return;
  }

  closing = true;
  worker.Post([weak = weak_from_this()] {
    if (auto self = weak.lock()) {
      self->stop_pending = true;
      self->route.reset();
      self->download_reply = {};
      self->download_stop.request_stop();
      for (const auto& [_, id] : self->snapshot_sends) {
        brpc::StartCancel(id);
      }

      self->FinishVoterChange(Canceled());
      self->MaybeFinishStop();
    }
  });
}

void LiveReplica::Impl::MaybeFinishStop() {
  if (stop_pending && driver && !downloading && !pruning && snapshot_sends.empty()) {
    FinishStop();
  }
}

void LiveReplica::Impl::FinishStop() {
  if (callbacks.before_close) {
    callbacks.before_close();
  }

  // A stop callback can reopen this replica. Close the files and
  // release the directory locks before calling it.
  driver.reset();
  options.driver.snapshot_backend.reset();
  directory_locks.clear();

  std::unique_lock lock(ingress);
  while (!stop_callbacks.empty()) {
    auto notify = std::exchange(stop_callbacks, {});
    lock.unlock();
    for (const auto& done : notify) {
      done();
    }
    lock.lock();
  }

  stop_complete = true;
  stopped.set_value();
}

LiveReplica::LiveReplica(std::shared_ptr<LiveRuntime> runtime, std::shared_ptr<Impl> impl)
    : runtime_(std::move(runtime)), impl_(std::move(impl)) {}

LiveReplica::~LiveReplica() { Join(); }

std::unique_ptr<LiveReplica> LiveReplica::Open(std::shared_ptr<LiveRuntime> runtime, Options options,
                                               Callbacks callbacks, std::error_code& ec) {
  if (!runtime || !callbacks.apply || options.max_queued == 0 || options.max_queued_rpc_bytes == 0 ||
      options.rpc_timeout_ms <= 0 || options.install_timeout_ms < options.rpc_timeout_ms ||
      options.snapshot_min_index_gap == 0) {
    ec = Invalid();
    return {};
  }

  auto& shared = *runtime->impl_;
  const auto slot = shared.next.fetch_add(1, std::memory_order_relaxed);
  auto& worker = *shared.replicas[slot % shared.replicas.size()];
  auto& downloads = *shared.downloads[slot % shared.downloads.size()];
  auto state = std::make_shared<Impl>(shared, worker, downloads, std::move(options), std::move(callbacks));
  auto result = std::make_shared<std::promise<std::error_code>>();
  auto opened = result->get_future();
  worker.Post([state, result] { result->set_value(state->Open()); });
  ec = opened.get();
  if (ec) {
    return {};
  }

  return std::unique_ptr<LiveReplica>(new LiveReplica(std::move(runtime), std::move(state)));
}

bool LiveReplica::Post(Command command) {
  return command &&
         impl_->Enqueue([command = std::move(command)](Impl& state) { command(*state.driver, detail::LiveNow()); });
}

bool LiveReplica::SetReadOnly(bool read_only, std::function<void(std::error_code, bool)> done) {
  return impl_->Enqueue(
      [read_only, done = std::move(done)](Impl& state) {
        auto ec = state.driver->SetReadOnly(read_only);
        if (done) {
          ReplicaView view;
          if (!ec) {
            ec = state.driver->GetView(view);
          }

          done(ec, !ec && view.read_only);
        }
      },
      true);
}

bool LiveReplica::ChangeVoters(uint64_t expected_term, std::vector<std::string> peers, Completion done) {
  return impl_->Enqueue([expected_term, peers = std::move(peers), done = std::move(done)](Impl& state) mutable {
    state.ChangeVoters(expected_term, std::move(peers), std::move(done));
  });
}

bool LiveReplica::AddVoter(uint64_t expected_term, std::string peer, Completion done) {
  return impl_->QueueVoterEdit(expected_term, std::move(peer), true, std::move(done));
}

bool LiveReplica::RemoveVoter(uint64_t expected_term, std::string peer, Completion done) {
  return impl_->QueueVoterEdit(expected_term, std::move(peer), false, std::move(done));
}

bool LiveReplica::SaveSnapshot(Completion done) {
  return impl_->Enqueue([done = std::move(done)](Impl& state) {
    const auto ec = state.SaveSnapshot(detail::LiveNow());
    if (done) {
      done(ec);
    }
  });
}

void LiveReplica::RequestStop(std::function<void()> done) { impl_->RequestStop(std::move(done)); }

void LiveReplica::Join() {
  RequestStop();
  impl_->joined.wait();
}

}  // namespace quorumkit::braft
