#include "services.hpp"

#include <braft/raft.h>

#include <cerrno>
#include <map>
#include <mutex>
#include <utility>

#include "../ip_address.hpp"
#include "../peer_endpoint.hpp"
#include "quorumkit/braft/node_services.hpp"

namespace quorumkit::braft::legacy {
namespace {

struct Registration {
  std::shared_ptr<LiveRuntime> runtime;

  RpcEndpoint::Authorize authorize;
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

std::error_code RegisterServices(brpc::Server& server, const butil::EndPoint& address, LiveRuntime::Options options) {
  if (options.server || address.port <= 0 || address.port > 65535 || !options.authorize) {
    return std::make_error_code(std::errc::invalid_argument);
  }

  auto& registry = Runtimes();
  std::scoped_lock lock(registry.mutex);
  std::erase_if(registry.entries, [](const auto& entry) { return entry.second.expired(); });
  if (registry.entries.contains(address)) {
    return std::make_error_code(std::errc::address_in_use);
  }

  // The services own the registration. The attached runtime does not own
  // the server, so destroying the services releases the runtime.
  auto entry = std::make_shared<Registration>();
  entry->authorize = std::move(options.authorize);
  options.authorize = [entry](auto method, const auto& from) { return entry->authorize(method, from); };
  options.server = &server;

  std::error_code error;
  entry->runtime = LiveRuntime::Start(std::move(options), error);
  if (!entry->runtime) {
    return error;
  }

  registry.entries.emplace(address, entry);
  return {};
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

namespace quorumkit::braft {

std::error_code AttachNodeServices(brpc::Server& server, const butil::EndPoint& address, LiveRuntime::Options options) {
  return legacy::RegisterServices(server, address, std::move(options));
}

}  // namespace quorumkit::braft

namespace braft {
namespace {

bool MatchSourceAddress(quorumkit::braft::RpcMethod method, const quorumkit::braft::RpcAddress& from) {
  if (method == quorumkit::braft::RpcMethod::kGetFile) {
    return true;
  }

  const std::string address(quorumkit::braft::detail::PeerEndpoint(from.sender));
  butil::EndPoint sender;
  return !address.empty() && !from.remote_ip.empty() && butil::str2endpoint(address.c_str(), &sender) == 0 &&
         quorumkit::braft::detail::IpAddress(sender) == from.remote_ip;
}

}  // namespace

int add_service(brpc::Server* server, const butil::EndPoint& address) {
  if (!server) {
    errno = EINVAL;
    return -1;
  }

  if (const auto ec = quorumkit::braft::AttachNodeServices(*server, address, {.authorize = MatchSourceAddress})) {
    errno = ec.value();
    return -1;
  }

  return 0;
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
