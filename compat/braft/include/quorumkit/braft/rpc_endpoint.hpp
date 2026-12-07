#ifndef QUORUMKIT_BRAFT_RPC_ENDPOINT_HPP
#define QUORUMKIT_BRAFT_RPC_ENDPOINT_HPP

#include "quorumkit/braft/rpc.hpp"
#include "quorumkit/braft/snapshot_rpc.hpp"

namespace quorumkit::braft {

// Share one listener across replicas. Authorization runs on RPC workers.
// The peer IDs in a request are claims. The host decides which connections
// can make those claims and which connections may fetch snapshot files.
class RpcEndpoint final {
 public:
  using Authorize = std::function<bool(RpcMethod, const RpcAddress&)>;
  using Lease = std::shared_ptr<const void>;

  [[nodiscard]] static std::unique_ptr<RpcEndpoint> Listen(std::string address, int threads, Authorize authorize,
                                                           std::error_code& ec);
  ~RpcEndpoint();

  [[nodiscard]] std::string Address() const;

  // Drop the lease to stop routing new calls. A worker that already took
  // the callback can still call it. Dispatch should hold only a weak link
  // to the replica queue. Release all queued replies before destruction.
  [[nodiscard]] Lease Register(std::string group, std::string peer, RpcDispatch dispatch, std::error_code& ec);

  // The request token holds the returned reader lease. The host keeps the
  // snapshot directory while a reader can use it.
  [[nodiscard]] std::error_code Export(const PublishedSnapshot& snapshot, std::string_view advertised_address,
                                       SnapshotExport& offer);

 private:
  struct Impl;
  explicit RpcEndpoint(std::unique_ptr<Impl> impl);

  std::unique_ptr<Impl> impl_;
};

}  // namespace quorumkit::braft

#endif
