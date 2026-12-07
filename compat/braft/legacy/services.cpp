#include "services.hpp"

#include <braft/raft.h>

#include <cerrno>
#include <map>
#include <mutex>

#include "../peer_endpoint.hpp"

namespace quorumkit::braft::legacy {
namespace {

struct Registration {
  std::shared_ptr<LiveRuntime> runtime;

  bool Allow(RpcMethod method, const RpcAddress& from) const {
    if (method == RpcMethod::kGetFile) {
      return true;
    }

    const std::string address(detail::PeerEndpoint(from.sender));
    butil::EndPoint sender;
    butil::ip_t remote;
    return !address.empty() && butil::str2endpoint(address.c_str(), &sender) == 0 &&
           butil::str2ip(from.remote_ip.c_str(), &remote) == 0 && sender.ip == remote;
  }
};

struct Registry {
  std::mutex mutex;
  std::map<butil::EndPoint, std::weak_ptr<Registration>> entries;
};

Registry& Runtimes() {
  static Registry registry;
  return registry;
}

std::shared_ptr<LiveRuntime> Lookup(const Registry& registry, butil::EndPoint address) {
  const auto found = registry.entries.find(address);
  if (found != registry.entries.end()) {
    if (auto registration = found->second.lock()) {
      return registration->runtime;
    }
  }

  return {};
}

int AddService(brpc::Server* server, butil::EndPoint address) {
  if (!server || address.port <= 0 || address.port > 65535) {
    errno = EINVAL;
    return -1;
  }

  auto& registry = Runtimes();
  std::scoped_lock lock(registry.mutex);
  std::erase_if(registry.entries, [](const auto& entry) { return entry.second.expired(); });
  if (registry.entries.contains(address)) {
    errno = EADDRINUSE;
    return -1;
  }

  // The services own the registration. The attached runtime does not own
  // the server, so destroying the services releases the runtime.
  auto entry = std::make_shared<Registration>();
  std::error_code error;
  entry->runtime = LiveRuntime::Start(
      {.authorize = [entry](auto method, const auto& from) { return entry->Allow(method, from); }, .server = server},
      error);
  if (!entry->runtime) {
    errno = error.value();
    return -1;
  }

  registry.entries.emplace(address, entry);
  return 0;
}

}  // namespace

std::shared_ptr<LiveRuntime> FindRuntime(butil::EndPoint address) {
  auto& registry = Runtimes();
  std::scoped_lock lock(registry.mutex);
  if (auto runtime = Lookup(registry, address)) {
    return runtime;
  }

  return Lookup(registry, butil::EndPoint(butil::IP_ANY, address.port));
}

}  // namespace quorumkit::braft::legacy

namespace braft {

int add_service(brpc::Server* server, const butil::EndPoint& address) {
  return quorumkit::braft::legacy::AddService(server, address);
}

int add_service(brpc::Server* server, int port) { return add_service(server, butil::EndPoint(butil::IP_ANY, port)); }

int add_service(brpc::Server* server, const char* address) {
  butil::EndPoint endpoint;
  if (!address || butil::str2endpoint(address, &endpoint) != 0) {
    errno = EINVAL;
    return -1;
  }

  return add_service(server, endpoint);
}

}  // namespace braft
