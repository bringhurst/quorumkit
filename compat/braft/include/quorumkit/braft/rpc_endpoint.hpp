#ifndef QUORUMKIT_BRAFT_RPC_ENDPOINT_HPP
#define QUORUMKIT_BRAFT_RPC_ENDPOINT_HPP

#include <optional>

#include "quorumkit/braft/append_entries.hpp"
#include "quorumkit/braft/rpc.hpp"
#include "quorumkit/braft/snapshot_files.hpp"
#include "quorumkit/braft/snapshot_rpc.hpp"

namespace brpc {
class Server;
}

namespace quorumkit::braft {

// Share one listener across replicas. Authorization runs on RPC workers.
// The peer IDs in a request are claims. The host decides which connections
// can make those claims and which connections may fetch snapshot files.
class RpcEndpoint final {
 public:
  using Authorize = std::function<bool(RpcMethod, const RpcAddress&)>;
  using Lease = std::shared_ptr<const void>;
  using LookupLeader = std::function<std::optional<std::string>()>;

  // The CLI policy runs for each method. A call without a peer ID needs
  // approval for the group and for each peer it uses.
  [[nodiscard]] static std::unique_ptr<RpcEndpoint> Listen(std::string address, int threads, Authorize authorize,
                                                           std::error_code& ec, Authorize authorize_cli = {});

  // Add the services before the caller starts its server. The server owns
  // the services and must outlive the endpoint. Closing the endpoint stops
  // new routing. The caller stops and joins the server.
  [[nodiscard]] static std::unique_ptr<RpcEndpoint> Attach(brpc::Server& server, Authorize authorize,
                                                           std::error_code& ec, Authorize authorize_cli = {});
  ~RpcEndpoint();

  [[nodiscard]] std::string Address() const;

  // Drop the lease to stop routing new calls. A worker that already took
  // the callback can still call it. Dispatch should hold only a weak link
  // to the replica queue. Release all queued replies before destruction.
  // The optional leader callback can run concurrently on RPC workers.
  // A route with accept_cli off still serves Raft RPCs. Check append limits
  // before copying the request into a packet for the replica queue.
  [[nodiscard]] Lease Register(std::string group, std::string peer, RpcDispatch dispatch, std::error_code& ec,
                               LookupLeader leader = {}, bool accept_cli = true,
                               AppendEntriesLimits append_limits = {});

  // The request token holds the returned reader lease. The host keeps the
  // snapshot directory while a reader can use it.
  [[nodiscard]] std::error_code Export(const PublishedSnapshot& snapshot, std::string_view advertised_address,
                                       SnapshotExport& offer, std::shared_ptr<const SnapshotRateLimit> rate_limit = {});

  // Register a caller-owned image on the same authorized file service.
  // The opener must keep the image readable until all active reads finish.
  [[nodiscard]] std::error_code Export(const SnapshotManifest& manifest, SnapshotFiles::OpenPayload open,
                                       std::string_view advertised_address, SnapshotExport& offer,
                                       std::shared_ptr<const SnapshotRateLimit> rate_limit = {});

 private:
  struct Impl;
  explicit RpcEndpoint(std::unique_ptr<Impl> impl);

  std::unique_ptr<Impl> impl_;
};

}  // namespace quorumkit::braft

#endif
