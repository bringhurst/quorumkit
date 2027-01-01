#ifndef QUORUMKIT_BRAFT_LIVE_INTERNAL_HPP
#define QUORUMKIT_BRAFT_LIVE_INTERNAL_HPP

#include <brpc/channel.h>

#include <atomic>
#include <condition_variable>
#include <deque>
#include <future>
#include <map>
#include <mutex>
#include <stop_token>
#include <thread>
#include <utility>

#include "quorumkit/braft/live_replica.hpp"
#include "storage/file.hpp"

namespace quorumkit::braft {
namespace detail {

TimeMs LiveNow();
std::string NormalizeIpEndpoint(const std::string& address);

class LiveWorker final {
 public:
  LiveWorker();
  ~LiveWorker();

  void Post(std::function<void()> task, TimeMs due = LiveNow());

 private:
  void Run();

  std::mutex mutex_;
  std::condition_variable ready_;
  std::multimap<TimeMs, std::function<void()>> jobs_;
  bool stopping_ = false;
  std::thread thread_;
};

}  // namespace detail

struct LiveRuntime::Impl {
  std::unique_ptr<RpcEndpoint> endpoint;
  std::shared_ptr<const brpc::Authenticator> authenticator;
  ResolvePeer resolve_peer;
  OutboundFamily outbound_family = OutboundFamily::kAny;
  bool cli_enabled = false;
  std::vector<std::unique_ptr<detail::LiveWorker>> replicas;
  std::vector<std::unique_ptr<detail::LiveWorker>> downloads;
  std::vector<std::unique_ptr<detail::LiveWorker>> appends;
  std::atomic<std::size_t> next{0};
};

struct LiveReplica::Impl : public std::enable_shared_from_this<Impl> {
  using Event = std::function<void(Impl&)>;

  struct VoterChange {
    uint64_t term;
    std::vector<std::string> target;
    Completion done;
  };

  Impl(LiveRuntime::Impl& runtime, std::size_t slot, Options options, Callbacks callbacks)
      : endpoint(*runtime.endpoint),
        worker(*runtime.replicas[slot % runtime.replicas.size()]),
        downloads(*runtime.downloads[slot % runtime.downloads.size()]),
        appends(runtime.appends.empty() ? nullptr : runtime.appends[slot % runtime.appends.size()].get()),
        authenticator(runtime.authenticator),
        resolve_peer(runtime.resolve_peer),
        outbound_family(runtime.outbound_family),
        cli_enabled(runtime.cli_enabled && options.accept_cli),
        options(std::move(options)),
        callbacks(std::move(callbacks)),
        joined(stopped.get_future().share()) {}

  void Schedule(Event event, TimeMs due = detail::LiveNow());
  bool Enqueue(Event event, bool completion = false, std::size_t rpc_bytes = 0);
  RpcEndpoint::Lease ReserveRoute(std::error_code& ec);
  std::error_code Open();
  void AfterEvent();
  void Tick(TimeMs scheduled);

  struct Download {
    uint64_t id;
    raft::LogPosition cut;
    std::shared_ptr<StagedSnapshot> stage{};
    std::error_code error{};
  };

  void Receive(RpcMethod method, const RpcPacket& packet, RpcReply reply);
  void ReceiveAppend(const RpcPacket& packet, RpcReply reply);
  void FinishAppend(const raft::AppendWrite::Completion& completion, RpcReply reply);
  void FinishDownload(Download result);
  void QueueReply(RequestToken token, std::error_code ec, RpcPacket reply, TimeMs sent = 0);
  void SendSnapshot(std::shared_ptr<brpc::Channel> channel, OutboundRequest request, std::shared_ptr<const void> slot);
  void Send(OutboundRequest request);

  void QueuePrune(uint64_t index);
  void FinishPrune(uint64_t index, std::error_code error, const SnapshotPrune& pass);
  void SaveSnapshot(TimeMs now, Completion done, CaptureTrigger trigger = CaptureTrigger::kManual);
  void FinishSnapshot(std::shared_ptr<SnapshotWrite> write, std::error_code error, Completion done,
                      CaptureTrigger trigger);
  void ReportCapture(CaptureTrigger trigger, std::error_code error, bool skipped);

  std::error_code TransferLeadership(const RpcPacket& packet);
  void ChangePeers(RpcMethod method, const RpcPacket& packet, RpcReply reply);
  bool QueueVoterEdit(uint64_t term, std::string peer, bool add, Completion done);
  void ChangeVoters(uint64_t term, std::vector<std::string> peers, Completion done);
  void ObserveVoterChange(const ReplicaView& view);
  void FinishVoterChange(std::error_code ec);

  void RequestStop(std::function<void()> done);
  void MaybeFinishStop();
  void FinishStop();

  RpcEndpoint& endpoint;
  detail::LiveWorker& worker;
  detail::LiveWorker& downloads;
  detail::LiveWorker* const appends;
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
  bool appending = false;
  std::deque<Event> deferred;
  bool stop_pending = false;
  std::optional<VoterChange> voter_change;
  RpcEndpoint::Lease route;
  std::map<std::pair<std::string, int>, std::shared_ptr<brpc::Channel>> channels;
  std::map<uint64_t, brpc::CallId> snapshot_sends;
  RpcReply download_reply;
  std::stop_source download_stop;
  std::optional<TimeMs> timer;
  std::optional<TimeMs> snapshot_due;
  uint64_t prune_requested = 0;
  uint64_t prune_completed = 0;
  bool prune_retry = false;
  bool downloading = false;
  bool saving = false;
  bool pruning = false;
  bool failed = false;
};

}  // namespace quorumkit::braft

#endif
