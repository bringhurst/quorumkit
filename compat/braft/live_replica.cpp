#include "quorumkit/braft/live_replica.hpp"

#include <brpc/channel.h>
#include <butil/time.h>
#include <time.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <future>
#include <map>
#include <mutex>
#include <stop_token>
#include <thread>
#include <utility>

#include "cli.pb.h"
#include "file.hpp"
#include "ip_address.hpp"
#include "peer_endpoint.hpp"
#include "quorumkit/braft/snapshot_files.hpp"
#include "rpc_call.hpp"
#include "segment_storage.hpp"
#include "snapshot_client.hpp"
#include "snapshot_payload.hpp"

namespace quorumkit::braft {
namespace {

TimeMs Now() {
  // Include time spent in system suspend without using the wall clock.
#if defined(__APPLE__)
  constexpr auto kClock = CLOCK_MONOTONIC_RAW;
#elif defined(CLOCK_BOOTTIME)
  constexpr auto kClock = CLOCK_BOOTTIME;
#else
  constexpr auto kClock = CLOCK_MONOTONIC;
#endif

  timespec time;
  if (clock_gettime(kClock, &time) != 0) {
    std::terminate();
  }

  return static_cast<TimeMs>(time.tv_sec) * 1000 + static_cast<TimeMs>(time.tv_nsec) / 1'000'000;
}

std::error_code Invalid() { return std::make_error_code(std::errc::invalid_argument); }

std::error_code Busy() { return std::make_error_code(std::errc::no_buffer_space); }

std::error_code Canceled() { return std::make_error_code(std::errc::operation_canceled); }

void EditVoter(std::vector<std::string>& voters, const std::string& peer, bool add) {
  if (!add) {
    std::erase(voters, peer);
  } else if (std::ranges::find(voters, peer) == voters.end()) {
    voters.push_back(peer);
  }
}

class Worker final {
 public:
  Worker() : thread_([this] { Run(); }) {}

  ~Worker() {
    {
      std::scoped_lock lock(mutex_);
      stopping_ = true;
    }

    ready_.notify_one();
    thread_.join();
  }

  void Post(std::function<void()> task, TimeMs due = Now()) {
    {
      std::scoped_lock lock(mutex_);
      jobs_.emplace(due, std::move(task));
    }

    ready_.notify_one();
  }

 private:
  void Run() {
    std::unique_lock lock(mutex_);
    while (!stopping_) {
      if (jobs_.empty()) {
        ready_.wait(lock);
        continue;
      }

      const auto now = Now();
      const auto first = jobs_.begin();
      if (first->first > now) {
        ready_.wait_for(lock, std::chrono::milliseconds(first->first - now));
        continue;
      }

      auto task = std::move(first->second);
      jobs_.erase(first);
      lock.unlock();
      task();
      task = {};
      lock.lock();
    }
  }

  std::mutex mutex_;
  std::condition_variable ready_;
  std::multimap<TimeMs, std::function<void()>> jobs_;
  bool stopping_ = false;
  std::thread thread_;
};

struct Connection {
  explicit Connection(std::shared_ptr<const brpc::Authenticator> authenticator)
      : authenticator(std::move(authenticator)) {}

  std::shared_ptr<const brpc::Authenticator> authenticator;
  brpc::Channel channel;
};

std::shared_ptr<brpc::Channel> Connect(const std::string& address, int timeout_ms,
                                       std::shared_ptr<const brpc::Authenticator> authenticator,
                                       const char* load_balancer = nullptr) {
  auto connection = std::make_shared<Connection>(std::move(authenticator));
  brpc::ChannelOptions options;
  options.protocol = "baidu_std";
  options.max_retry = 0;
  options.timeout_ms = timeout_ms;
  options.connect_timeout_ms = std::min(1000, timeout_ms);
  options.auth = connection->authenticator.get();
  if (connection->channel.Init(address.c_str(), load_balancer, &options) != 0) {
    return {};
  }

  return {connection, &connection->channel};
}

std::string NormalizeIpEndpoint(const std::string& address) {
  butil::EndPoint endpoint;
  if (address.empty() || detail::EndpointPrefix(address) != address ||
      butil::str2endpoint(address.c_str(), &endpoint) != 0) {
    return {};
  }

  const auto port = std::string_view(address).substr(address.rfind(':') + 1);
  if (port.find_first_not_of('0') == std::string_view::npos) {
    return {};
  }

  // A mapped IPv6 literal would dial IPv4 and bypass a family restriction.
  if (address.front() == '[' && detail::IpAddress(endpoint).find(':') == std::string::npos) {
    return {};
  }

  return butil::endpoint2str(endpoint).c_str();
}

bool MatchesFamily(std::string_view endpoint, LiveRuntime::OutboundFamily family) {
  using Family = LiveRuntime::OutboundFamily;
  return !endpoint.empty() && (family == Family::kAny || (endpoint.front() == '[') == (family == Family::kIPv6));
}

bool AllowsOutbound(const std::string& address, LiveRuntime::OutboundFamily family) {
  return family == LiveRuntime::OutboundFamily::kAny || MatchesFamily(NormalizeIpEndpoint(address), family);
}

std::string AddressPool(std::vector<std::string> addresses, LiveRuntime::OutboundFamily family) {
  for (auto& address : addresses) {
    address = NormalizeIpEndpoint(address);
    if (address.empty()) {
      return {};
    }
  }

  std::erase_if(addresses, [family](const auto& address) { return !MatchesFamily(address, family); });
  if (addresses.empty()) {
    return {};
  }

  std::ranges::sort(addresses);
  addresses.erase(std::unique(addresses.begin(), addresses.end()), addresses.end());
  if (addresses.size() == 1) {
    return std::move(addresses.front());
  }

  std::string pool = "list://" + addresses.front();
  for (std::size_t i = 1; i < addresses.size(); ++i) {
    pool += ',';
    pool += addresses[i];
  }

  return pool;
}

}  // namespace

struct LiveRuntime::Impl {
  std::unique_ptr<RpcEndpoint> endpoint;
  std::shared_ptr<const brpc::Authenticator> authenticator;
  ResolvePeer resolve_peer;
  OutboundFamily outbound_family = OutboundFamily::kAny;
  bool cli_enabled = false;
  std::vector<std::unique_ptr<Worker>> replicas;
  std::vector<std::unique_ptr<Worker>> downloads;
  std::atomic<std::size_t> next{0};
};

LiveRuntime::LiveRuntime(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
LiveRuntime::~LiveRuntime() = default;

std::shared_ptr<LiveRuntime> LiveRuntime::Start(Options options, std::error_code& ec) {
  if (!options.authorize || options.replica_workers == 0 || options.snapshot_workers == 0 ||
      (options.server && (!options.listen.empty() || options.rpc_threads != 0))) {
    ec = Invalid();
    return {};
  }

  auto impl = std::make_unique<Impl>();
  impl->authenticator = std::move(options.client_authenticator);
  impl->resolve_peer = std::move(options.resolve_peer);
  impl->outbound_family = options.outbound_family;
  impl->cli_enabled = static_cast<bool>(options.authorize_cli);
  try {
    for (std::size_t i = 0; i < options.replica_workers; ++i) {
      impl->replicas.push_back(std::make_unique<Worker>());
    }

    for (std::size_t i = 0; i < options.snapshot_workers; ++i) {
      impl->downloads.push_back(std::make_unique<Worker>());
    }
  } catch (const std::system_error& error) {
    ec = error.code();
    return {};
  }

  if (options.server) {
    impl->endpoint =
        RpcEndpoint::Attach(*options.server, std::move(options.authorize), ec, std::move(options.authorize_cli));
  } else {
    impl->endpoint = RpcEndpoint::Listen(std::move(options.listen), options.rpc_threads, std::move(options.authorize),
                                         ec, std::move(options.authorize_cli));
  }

  if (!impl->endpoint) {
    return {};
  }

  return std::shared_ptr<LiveRuntime>(new LiveRuntime(std::move(impl)));
}

std::string LiveRuntime::Address() const { return impl_->endpoint->Address(); }

bool LiveRuntime::CliEnabled() const { return impl_->cli_enabled; }

std::error_code LiveRuntime::ExportSnapshot(const PublishedSnapshot& snapshot, std::string_view address,
                                            SnapshotExport& offer,
                                            std::shared_ptr<const SnapshotRateLimit> rate_limit) {
  return impl_->endpoint->Export(snapshot, address, offer, std::move(rate_limit));
}

std::error_code LiveRuntime::ExportSnapshot(const SnapshotManifest& manifest, SnapshotFiles::OpenPayload open,
                                            std::string_view address, SnapshotExport& offer,
                                            std::shared_ptr<const SnapshotRateLimit> rate_limit) {
  return impl_->endpoint->Export(manifest, std::move(open), address, offer, std::move(rate_limit));
}

struct LiveReplica::Impl : public std::enable_shared_from_this<Impl> {
  using Event = std::function<void(Impl&)>;

  struct VoterChange {
    uint64_t term;
    std::vector<std::string> target;
    Completion done;
  };

  Impl(LiveRuntime::Impl& runtime, Worker& worker, Worker& downloads, Options options, Callbacks callbacks)
      : endpoint(*runtime.endpoint),
        worker(worker),
        downloads(downloads),
        authenticator(runtime.authenticator),
        resolve_peer(runtime.resolve_peer),
        outbound_family(runtime.outbound_family),
        cli_enabled(runtime.cli_enabled && options.accept_cli),
        options(std::move(options)),
        callbacks(std::move(callbacks)),
        joined(stopped.get_future().share()) {}

  bool Enqueue(Event event, bool completion = false, std::size_t rpc_bytes = 0) {
    std::scoped_lock lock(ingress);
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

  RpcEndpoint::Lease ReserveRoute(std::error_code& ec) {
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
        ec, std::move(lookup), cli_enabled);
  }

  std::error_code Open() {
    const auto legacy_address = detail::PeerEndpoint(options.replica.local_peer);
    const auto& advertised = options.driver.snapshot_address;
    const std::string address = advertised.empty() ? std::string(legacy_address) : advertised;
    if ((!resolve_peer && legacy_address.empty()) || (!advertised.empty() && NormalizeIpEndpoint(advertised).empty())) {
      return Invalid();
    }

    const auto paths = detail::StoragePaths(options.replica);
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
    if (auto ec = detail::PrepareStorage(options.replica, paths, storage_locks, backend)) {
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
          const auto endpoint = NormalizeIpEndpoint(std::string(source));
          return !endpoint.empty() && std::ranges::any_of(resolve_peer(group, sender), [&](const auto& address) {
            return NormalizeIpEndpoint(address) == endpoint;
          });
        };
      }
    }

    const Driver::StartupCallbacks startup{
        .prepare = callbacks.prepare, .load = callbacks.load, .following_changed = callbacks.following_changed};
    auto opened = Driver::Open(options.replica, options.driver, Now(), callbacks.apply, ec, &startup);
    if (!opened) {
      return ec;
    }

    directory_locks = std::move(storage_locks);
    driver = std::move(opened);
    route = std::move(registration);
    if (options.snapshot_interval_ms != 0 && (callbacks.capture || backend)) {
      snapshot_due = Now() + options.snapshot_interval_ms;
    }

    {
      std::scoped_lock lock(ingress);
      accepting = true;
    }

    AfterEvent();
    return {};
  }

  void Receive(RpcMethod method, const RpcPacket& packet, RpcReply reply) {
    if (method == RpcMethod::kCaptureSnapshot) {
      reply(SaveSnapshot(Now()), {});
      return;
    }

    if (method == RpcMethod::kTransferLeader) {
      reply(TransferLeadership(packet), {});
      return;
    }

    if (method == RpcMethod::kAddPeer || method == RpcMethod::kRemovePeer || method == RpcMethod::kChangePeers) {
      ChangePeers(method, packet, std::move(reply));
      return;
    }

    RpcPacket response;
    if (method != RpcMethod::kInstallSnapshot) {
      const auto now = Now();
      const auto ec = driver->Receive(now, method, packet, response);
      if (method == RpcMethod::kAppendEntries && options.replica.group_id == "catchup" &&
          std::getenv("QUORUMKIT_TRACE_CATCHUP")) {
        std::fprintf(stderr, "%ju %s receive append done=%ju error=%d\n", uintmax_t(now),
                     options.replica.local_peer.c_str(), uintmax_t(Now()), ec.value());
      }

      reply(ec, std::move(response));
      return;
    }

    if (!callbacks.load && !options.driver.snapshot_backend) {
      reply(std::make_error_code(std::errc::not_supported), {});
      return;
    }

    if (download_reply) {
      reply(std::make_error_code(std::errc::operation_in_progress), {});
      return;
    }

    std::shared_ptr<const void> slot;
    if (options.admit_snapshot) {
      slot = options.admit_snapshot(SnapshotDirection::kReceive);
      if (!slot) {
        reply(std::make_error_code(std::errc::device_or_resource_busy), {});
        return;
      }
    }

    std::optional<SnapshotDownloadTask> task;
    const auto ec = driver->BeginSnapshotInstall(Now(), packet, task, response);
    if (ec || !task) {
      reply(ec, std::move(response));
      return;
    }

    download_reply = std::move(reply);
    downloading = true;
    downloads.Post([weak = weak_from_this(), task = std::move(*task), timeout = options.rpc_timeout_ms,
                    retry_window_ms = options.install_timeout_ms, limits = options.download,
                    stop = download_stop.get_token(), authenticator = authenticator, family = outbound_family,
                    slot = std::move(slot)]() mutable {
      const bool connect = !stop.stop_requested() && AllowsOutbound(task.reader.address, family);
      const auto channel = connect ? Connect(task.reader.address, timeout, authenticator) : nullptr;
      std::shared_ptr<StagedSnapshot> stage;
      if (channel) {
        const StagedSnapshot::Fetch fetch = [&](const RpcPacket& request, RpcPacket& response) {
          return detail::CallRpc(*channel, RpcMethod::kGetFile, request, response, stop);
        };
        const StagedSnapshot::WaitForRetry retry = [&](auto elapsed) {
          const auto& rate = limits.rate_limit;
          const auto delay = rate && rate->retry_delay ? rate->retry_delay() : std::chrono::milliseconds(100);
          return detail::WaitForSnapshotRetry(elapsed, std::chrono::milliseconds(retry_window_ms), delay, stop);
        };
        std::error_code ignored;
        stage =
            StagedSnapshot::Download(task.storage, task.expected, task.reader.reader_id, limits, fetch, ignored, retry);
      }

      slot.reset();
      if (auto self = weak.lock()) {
        self->worker.Post([weak, id = task.id, stage = std::move(stage)]() mutable {
          if (auto state = weak.lock()) {
            state->FinishDownload(id, std::move(stage));
          }
        });
      }
    });
  }

  void FinishDownload(uint64_t id, std::shared_ptr<StagedSnapshot> stage) {
    downloading = false;
    if (stop_pending) {
      stage.reset();
      MaybeFinishStop();
      return;
    }

    RpcPacket response;
    auto reply = std::exchange(download_reply, {});
    const auto ec = driver->CompleteSnapshotInstall(Now(), id, stage.get(), callbacks.load, response);
    reply(ec, std::move(response));
    AfterEvent();
  }

  void QueueReply(RequestToken token, std::error_code ec, RpcPacket reply, TimeMs sent = 0) {
    token.snapshot_reader.reset();
    const bool trace = options.replica.group_id == "catchup" && std::getenv("QUORUMKIT_TRACE_CATCHUP") &&
                       (token.method == RpcMethod::kAppendEntries || token.method == RpcMethod::kInstallSnapshot);
    const auto arrival = trace ? Now() : 0;
    const auto number = token.replication_id;
    const bool queued = Enqueue(
        [token = std::move(token), ec, reply = std::move(reply), sent, arrival](Impl& state) mutable {
          const auto now = Now();
          const auto error =
              state.driver->Complete(now, token, ec ? std::nullopt : std::optional{std::move(reply)}, sent);
          if (arrival != 0) {
            std::fprintf(stderr, "%ju %s transport complete id=%ju arrive=%ju method=%d rpc=%d driver=%d\n",
                         uintmax_t(now), state.options.replica.local_peer.c_str(), uintmax_t(token.replication_id),
                         uintmax_t(arrival), static_cast<int>(token.method), ec.value(), error.value());
          }
        },
        true);
    if (trace && !queued) {
      std::fprintf(stderr, "%ju %s drop transport completion id=%ju rpc=%d\n", uintmax_t(arrival),
                   options.replica.local_peer.c_str(), uintmax_t(number), ec.value());
    }
  }

  void SendSnapshot(std::shared_ptr<brpc::Channel> channel, OutboundRequest request, std::shared_ptr<const void> slot) {
    const auto number = request.token.replication_id;
    const auto id = detail::StartRpc(
        *channel, RpcMethod::kInstallSnapshot, request.packet,
        [weak = weak_from_this(), channel, token = std::move(request.token), slot = std::move(slot)](
            auto ec, auto reply) mutable {
          slot.reset();
          token.snapshot_reader.reset();
          if (auto self = weak.lock()) {
            self->worker.Post([weak, token = std::move(token), ec, reply = std::move(reply)]() mutable {
              if (auto state = weak.lock()) {
                state->snapshot_sends.erase(token.replication_id);
                if (state->stop_pending) {
                  state->MaybeFinishStop();
                } else {
                  state->QueueReply(std::move(token), ec, std::move(reply));
                }
              }
            });
          }
        });
    if (id) {
      snapshot_sends.emplace(number, *id);
    }
  }

  void Send(OutboundRequest request) {
    const auto address = resolve_peer
                             ? AddressPool(resolve_peer(options.replica.group_id, request.token.peer), outbound_family)
                             : std::string(detail::PeerEndpoint(request.token.peer));
    const auto method = request.token.method;
    const auto timeout = method == RpcMethod::kInstallSnapshot ? options.install_timeout_ms : options.rpc_timeout_ms;
    const auto key = std::make_pair(address, timeout);
    auto existing = channels.find(key);
    if (existing == channels.end() && !address.empty() && (resolve_peer || AllowsOutbound(address, outbound_family))) {
      const char* balancer = address.starts_with("list://") ? "rr" : nullptr;
      if (auto channel = Connect(address, timeout, authenticator, balancer)) {
        if (channels.size() >= 256) {
          channels.clear();
        }

        existing = channels.emplace(key, std::move(channel)).first;
      }
    }

    if (existing == channels.end()) {
      QueueReply(std::move(request.token), std::make_error_code(std::errc::host_unreachable), {});
      return;
    }

    const auto channel = existing->second;
    if (method == RpcMethod::kInstallSnapshot) {
      std::shared_ptr<const void> slot;
      if (options.admit_snapshot) {
        slot = options.admit_snapshot(SnapshotDirection::kSend);
        if (!slot) {
          QueueReply(std::move(request.token), std::make_error_code(std::errc::device_or_resource_busy), {});
          return;
        }
      }

      SendSnapshot(channel, std::move(request), std::move(slot));
      return;
    }

    const auto sent = method == RpcMethod::kAppendEntries ? static_cast<TimeMs>(butil::monotonic_time_ms()) : 0;
    SendRpc(*channel, method, std::move(request.packet),
            [weak = weak_from_this(), channel, token = std::move(request.token), sent](auto ec, auto reply) mutable {
              if (auto self = weak.lock()) {
                self->QueueReply(std::move(token), ec, std::move(reply), sent);
              }
            });
  }

  void QueuePrune(uint64_t index) {
    if (!options.prune_snapshots || pruning || index <= prune_through) {
      return;
    }

    pruning = true;
    prune_through = index;
    downloads.Post([weak = weak_from_this(), directory = detail::StoragePaths(options.replica).snapshot, index] {
      const auto error = PruneSnapshots(directory, static_cast<int64_t>(index));
      if (auto self = weak.lock()) {
        self->worker.Post([weak, index, error] {
          if (auto state = weak.lock()) {
            state->FinishPrune(index, error);
          }
        });
      }
    });
  }

  void FinishPrune(uint64_t index, std::error_code error) {
    pruning = false;
    if (stop_pending) {
      MaybeFinishStop();
      return;
    }

    ReplicaView view;
    if (!driver->GetView(view)) {
      if (error && view.snapshot.index == index && callbacks.prune_failed) {
        callbacks.prune_failed(error);
      }

      QueuePrune(view.snapshot.index);
    }
  }

  void AfterEvent() {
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
            self->Tick();
          }
        },
        *due);
  }

  std::error_code TransferLeadership(const RpcPacket& packet) {
    compat::wire::TransferLeaderRequest request;
    if (!request.ParseFromString(packet.body)) {
      return Invalid();
    }

    std::optional<std::string> peer;
    if (request.has_peer_id()) {
      if (detail::PeerEndpoint(request.peer_id()).empty()) {
        return Invalid();
      }

      peer = request.peer_id();
    }

    Status status;
    if (auto ec = driver->GetStatus(status)) {
      return ec;
    }

    return driver->TransferLeadership(Now(), status.hard_state.term, std::move(peer));
  }

  void ChangePeers(RpcMethod method, const RpcPacket& packet, RpcReply reply) {
    ReplicaView view;
    if (auto ec = driver->GetView(view)) {
      reply(ec, {});
      return;
    }

    const auto& current = view.voters.peers;
    std::vector<std::string> target;
    if (method == RpcMethod::kChangePeers) {
      compat::wire::ChangePeersRequest request;
      if (!request.ParseFromString(packet.body)) {
        reply(Invalid(), {});
        return;
      }

      target.assign(request.new_peers().begin(), request.new_peers().end());
    } else {
      compat::wire::PeerChangeRequest request;
      if (!request.ParseFromString(packet.body) || detail::PeerEndpoint(request.peer_id()).empty()) {
        reply(Invalid(), {});
        return;
      }

      target = current;
      EditVoter(target, request.peer_id(), method == RpcMethod::kAddPeer);
    }

    if (std::ranges::any_of(target, [](const auto& peer) { return detail::PeerEndpoint(peer).empty(); })) {
      reply(Invalid(), {});
      return;
    }

    compat::wire::ChangePeersResponse response;
    for (const auto& peer : current) {
      response.add_old_peers(peer);
    }

    for (const auto& peer : target) {
      response.add_new_peers(peer);
    }

    RpcPacket result;
    if (!response.SerializeToString(&result.body)) {
      reply(std::make_error_code(std::errc::io_error), {});
      return;
    }

    ChangeVoters(
        view.status.hard_state.term, std::move(target),
        [reply = std::move(reply), result = std::move(result)](auto ec) mutable { reply(ec, std::move(result)); });
  }

  bool QueueVoterEdit(uint64_t term, std::string peer, bool add, Completion done) {
    return Enqueue([term, peer = std::move(peer), add, done = std::move(done)](Impl& state) mutable {
      ReplicaView view;
      auto ec = state.driver->GetView(view);
      if (!ec && detail::PeerEndpoint(peer).empty()) {
        ec = Invalid();
      }

      if (ec) {
        if (done) {
          done(ec);
        }
        return;
      }

      auto voters = std::move(view.voters.peers);
      EditVoter(voters, peer, add);
      state.ChangeVoters(term, std::move(voters), std::move(done));
    });
  }

  void ChangeVoters(uint64_t term, std::vector<std::string> peers, Completion done) {
    const auto ec = voter_change ? std::make_error_code(std::errc::operation_in_progress)
                                 : driver->ChangeVoters(Now(), term, peers);
    if (ec) {
      if (done) {
        done(ec);
      }
      return;
    }

    voter_change = VoterChange{term, std::move(peers), std::move(done)};
  }

  void ObserveVoterChange(const ReplicaView& view) {
    if (!voter_change) {
      return;
    }

    const auto& target = voter_change->target;
    const auto& voters = view.voters.peers;
    if (!view.changing_voters && view.applied >= view.configuration_index &&
        std::is_permutation(voters.begin(), voters.end(), target.begin(), target.end())) {
      FinishVoterChange({});
    } else if (view.status.role != QUORUMKIT_LEADER || view.status.hard_state.term != voter_change->term) {
      FinishVoterChange(std::make_error_code(std::errc::operation_not_permitted));
    } else if (!view.changing_voters) {
      FinishVoterChange(std::make_error_code(std::errc::timed_out));
    }
  }

  void FinishVoterChange(std::error_code ec) {
    auto change = std::exchange(voter_change, std::nullopt);
    if (change && change->done) {
      change->done(ec);
    }
  }

  std::error_code SaveSnapshot(TimeMs now) {
    if (!callbacks.capture && !options.driver.snapshot_backend) {
      return Invalid();
    }

    ReplicaView view;
    if (auto ec = driver->GetView(view)) {
      return ec;
    }

    if (view.applied - view.snapshot.index < options.snapshot_min_index_gap) {
      return {};
    }

    return driver->SaveSnapshot(now, callbacks.capture);
  }

  void Tick() {
    const auto now = Now();
    (void)driver->Tick(now);
    if (snapshot_due && now >= *snapshot_due) {
      snapshot_due = now + options.snapshot_interval_ms;
      (void)SaveSnapshot(now);
    }

    AfterEvent();
  }

  void RequestStop(std::function<void()> done) {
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

  void MaybeFinishStop() {
    if (stop_pending && driver && !downloading && !pruning && snapshot_sends.empty()) {
      FinishStop();
    }
  }

  void FinishStop() {
    if (callbacks.before_close) {
      callbacks.before_close();
    }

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

  RpcEndpoint& endpoint;
  Worker& worker;
  Worker& downloads;
  const std::shared_ptr<const brpc::Authenticator> authenticator;
  const LiveRuntime::ResolvePeer resolve_peer;
  const LiveRuntime::OutboundFamily outbound_family;
  const bool cli_enabled;
  Options options;
  Callbacks callbacks;

  std::mutex ingress;
  std::optional<std::string> known_leader;
  std::size_t queued = 0;
  std::size_t queued_rpc_bytes = 0;
  bool accepting = false;
  bool closing = false;
  bool stop_complete = false;
  std::vector<std::function<void()>> stop_callbacks;
  std::promise<void> stopped;
  std::shared_future<void> joined;

  std::vector<detail::File> directory_locks;
  std::unique_ptr<Driver> driver;
  bool stop_pending = false;
  std::optional<VoterChange> voter_change;
  RpcEndpoint::Lease route;
  std::map<std::pair<std::string, int>, std::shared_ptr<brpc::Channel>> channels;
  std::map<uint64_t, brpc::CallId> snapshot_sends;
  RpcReply download_reply;
  std::stop_source download_stop;
  std::optional<TimeMs> timer;
  std::optional<TimeMs> snapshot_due;
  uint64_t prune_through = 0;
  bool downloading = false;
  bool pruning = false;
  bool failed = false;
};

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
  return command && impl_->Enqueue([command = std::move(command)](Impl& state) { command(*state.driver, Now()); });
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
    const auto ec = state.SaveSnapshot(Now());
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
