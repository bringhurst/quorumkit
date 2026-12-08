#include "quorumkit/braft/rpc_endpoint.hpp"

#include <brpc/server.h>

#include <array>
#include <atomic>
#include <limits>
#include <map>
#include <mutex>
#include <random>
#include <utility>
#include <vector>

#include "cli.pb.h"
#include "peer_lists.hpp"
#include "quorumkit/braft/snapshot_files.hpp"

namespace quorumkit::braft {
namespace {

using ReplicaKey = std::pair<std::string, std::string>;

struct ReplicaRoute {
  RpcDispatch dispatch;
  RpcEndpoint::LookupLeader leader;
  bool accept_cli;
};

struct Routes {
  std::atomic<bool> closed = false;
  std::mutex mutex;
  std::map<ReplicaKey, std::shared_ptr<const ReplicaRoute>> replicas;
  std::map<int64_t, std::shared_ptr<const SnapshotFiles>> readers;
  std::random_device entropy;
};

template <typename Key, typename Table>
struct Registration {
  Registration(std::weak_ptr<Routes> owner, Key key) : owner(std::move(owner)), key(std::move(key)) {}

  ~Registration() {
    typename Table::node_type removed;
    if (auto routes = owner.lock(); routes && where) {
      std::scoped_lock lock(routes->mutex);
      removed = (routes.get()->*where).extract(key);
    }
  }

  std::weak_ptr<Routes> owner;
  Key key;
  Table Routes::* where = nullptr;
};

template <typename Key, typename Table>
RpcEndpoint::Lease Add(const std::shared_ptr<Routes>& routes, Table Routes::* where, Key key,
                       typename Table::mapped_type value) {
  auto lease = std::make_shared<Registration<Key, Table>>(routes, key);
  std::scoped_lock lock(routes->mutex);
  auto& entries = routes.get()->*where;
  if (entries.contains(key)) {
    return {};
  }

  entries.emplace(std::move(key), std::move(value));
  lease->where = where;
  return lease;
}

template <typename Key, typename Table>
typename Table::mapped_type Find(Routes& routes, Table Routes::* where, const Key& key) {
  std::scoped_lock lock(routes.mutex);
  const auto& entries = routes.*where;
  const auto it = entries.find(key);
  return it == entries.end() ? nullptr : it->second;
}

std::error_code Invalid() { return std::make_error_code(std::errc::invalid_argument); }

std::error_code NotFound() { return std::make_error_code(std::errc::no_such_file_or_directory); }

std::error_code Denied() { return std::make_error_code(std::errc::permission_denied); }

std::error_code Closed() { return std::make_error_code(std::errc::operation_canceled); }

std::vector<std::pair<std::string, std::shared_ptr<const ReplicaRoute>>> CliRoutes(Routes& routes,
                                                                                   const RpcAddress& address,
                                                                                   RpcMethod method) {
  std::scoped_lock lock(routes.mutex);
  std::vector<std::pair<std::string, std::shared_ptr<const ReplicaRoute>>> matches;
  for (auto it = routes.replicas.lower_bound({address.group, address.recipient});
       it != routes.replicas.end() && it->first.first == address.group; ++it) {
    const auto& peer = it->first.second;
    if (!address.recipient.empty() && peer != address.recipient) {
      break;
    }

    if (it->second->accept_cli && (method != RpcMethod::kGetLeader || it->second->leader)) {
      matches.emplace_back(peer, it->second);
    }
  }

  return matches;
}

void DispatchCli(Routes& routes, const RpcEndpoint::Authorize& authorize, RpcMethod method, RpcAddress address,
                 RpcPacket packet, RpcReply done) {
  if (!packet.attachment.empty() || !detail::ValidId(address.group) ||
      address.recipient.find('\0') != std::string::npos) {
    done(Invalid(), {});
    return;
  }

  if (!authorize(method, address)) {
    done(Denied(), {});
    return;
  }

  const auto matches = CliRoutes(routes, address, method);
  if (matches.empty()) {
    done(NotFound(), {});
    return;
  }

  if (method != RpcMethod::kGetLeader && matches.size() != 1) {
    done(Invalid(), {});
    return;
  }

  const bool group_query = address.recipient.empty();
  bool allowed = false;
  for (const auto& [peer, route] : matches) {
    if (group_query) {
      address.recipient = peer;
      if (!authorize(method, address)) {
        continue;
      }
    }

    allowed = true;
    if (method != RpcMethod::kGetLeader) {
      route->dispatch(method, std::move(packet), std::move(done));
      return;
    }

    if (auto leader = route->leader(); leader && !leader->empty()) {
      compat::wire::GetLeaderResponse reply;
      reply.set_leader_id(*leader);
      RpcPacket response;
      const auto error =
          reply.SerializeToString(&response.body) ? std::error_code{} : std::make_error_code(std::errc::io_error);
      done(error, std::move(response));
      return;
    }
  }

  done(allowed ? std::make_error_code(std::errc::resource_unavailable_try_again) : Denied(), {});
}

}  // namespace

struct RpcEndpoint::Impl {
  std::shared_ptr<Routes> routes = std::make_shared<Routes>();
  brpc::Server* server = nullptr;
  std::unique_ptr<brpc::Server> owned_server;
};

RpcEndpoint::RpcEndpoint(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}

RpcEndpoint::~RpcEndpoint() {
  impl_->routes->closed = true;
  if (auto* server = impl_->owned_server.get()) {
    server->Stop(0);
    server->Join();
  }
}

std::unique_ptr<RpcEndpoint> RpcEndpoint::Listen(std::string address, int threads, Authorize authorize,
                                                 std::error_code& ec, Authorize authorize_cli) {
  if (!detail::ValidId(address) || threads < 0) {
    ec = Invalid();
    return {};
  }

  auto server = std::make_unique<brpc::Server>();
  auto endpoint = Attach(*server, std::move(authorize), ec, std::move(authorize_cli));
  if (!endpoint) {
    return {};
  }

  brpc::ServerOptions options;
  options.num_threads = threads;
  options.has_builtin_services = false;
  if (server->Start(address.c_str(), &options) != 0) {
    ec = std::make_error_code(std::errc::io_error);
    return {};
  }

  endpoint->impl_->owned_server = std::move(server);
  return endpoint;
}

std::unique_ptr<RpcEndpoint> RpcEndpoint::Attach(brpc::Server& server, Authorize authorize, std::error_code& ec,
                                                 Authorize authorize_cli) {
  if (!authorize) {
    ec = Invalid();
    return {};
  }

  auto impl = std::make_unique<Impl>();
  impl->server = &server;
  const std::weak_ptr<Routes> weak = impl->routes;
  auto policy = std::make_shared<const Authorize>(std::move(authorize));
  auto raft = MakeAddressedRaftRpcService(
      [weak, policy](RpcMethod method, const RpcAddress& from, RpcPacket packet, RpcReply done) {
        const auto routes = weak.lock();
        if (!routes || routes->closed) {
          done(Closed(), {});
          return;
        }

        if (!(*policy)(method, from)) {
          done(Denied(), {});
          return;
        }

        const auto route = Find(*routes, &Routes::replicas, ReplicaKey{from.group, from.recipient});
        if (!route) {
          done(NotFound(), {});
          return;
        }

        route->dispatch(method, std::move(packet), std::move(done));
      });
  auto files = MakeAddressedFileRpcService(
      [weak, policy](RpcMethod method, const RpcAddress& from, RpcPacket packet, RpcReply done) {
        const auto routes = weak.lock();
        if (!routes || routes->closed) {
          done(Closed(), {});
          return;
        }

        if (!(*policy)(method, from)) {
          done(Denied(), {});
          return;
        }

        const auto reader = Find(*routes, &Routes::readers, from.reader_id);
        if (!reader) {
          done(NotFound(), {});
          return;
        }

        RpcPacket reply;
        const auto error = reader->GetFile(packet, reply);
        done(error, std::move(reply));
      });
  const bool cli_enabled = static_cast<bool>(authorize_cli);
  std::unique_ptr<google::protobuf::Service> cli;
  if (cli_enabled) {
    cli = MakeAddressedCliRpcService(
        [weak, policy = std::move(authorize_cli)](auto method, const auto& from, auto packet, auto done) {
          if (auto routes = weak.lock(); routes && !routes->closed) {
            DispatchCli(*routes, policy, method, from, std::move(packet), std::move(done));
          } else {
            done(Closed(), {});
          }
        });
  }

  std::array services{std::move(raft), std::move(files), std::move(cli)};
  std::array<google::protobuf::Service*, services.size()> registered{};
  const std::size_t count = cli_enabled ? services.size() : services.size() - 1;
  for (std::size_t i = 0; i < count; ++i) {
    if (!services[i] || server.AddService(services[i].get(), brpc::SERVER_OWNS_SERVICE) != 0) {
      while (i != 0) {
        server.RemoveService(registered[--i]);
      }

      ec = std::make_error_code(std::errc::io_error);
      return {};
    }

    registered[i] = services[i].release();
  }

  ec.clear();
  return std::unique_ptr<RpcEndpoint>(new RpcEndpoint(std::move(impl)));
}

std::string RpcEndpoint::Address() const { return butil::endpoint2str(impl_->server->listen_address()).c_str(); }

RpcEndpoint::Lease RpcEndpoint::Register(std::string group, std::string peer, RpcDispatch dispatch, std::error_code& ec,
                                         LookupLeader leader, bool accept_cli) {
  if (!detail::ValidId(group) || !detail::ValidId(peer) || !dispatch) {
    ec = Invalid();
    return {};
  }

  auto lease =
      Add(impl_->routes, &Routes::replicas, ReplicaKey{std::move(group), std::move(peer)},
          std::make_shared<const ReplicaRoute>(ReplicaRoute{std::move(dispatch), std::move(leader), accept_cli}));
  ec = lease ? std::error_code{} : std::make_error_code(std::errc::address_in_use);
  return lease;
}

namespace {

std::error_code OfferSnapshot(const std::shared_ptr<Routes>& routes, std::string_view advertised_address,
                              const auto& open, SnapshotExport& offer) {
  int64_t id;
  {
    std::scoped_lock lock(routes->mutex);
    std::uniform_int_distribution<int64_t> ids(1, std::numeric_limits<int64_t>::max());
    id = ids(routes->entropy);
  }

  auto uri = "remote://" + std::string(advertised_address) + "/" + std::to_string(id);
  RemoteSnapshotReader parsed;
  if (auto ec = ParseSnapshotUri(uri, parsed)) {
    return ec;
  }

  std::error_code ec;
  auto files = open(id, ec);
  if (ec) {
    return ec;
  }

  auto lease = Add(routes, &Routes::readers, id, std::shared_ptr<const SnapshotFiles>(std::move(files)));
  if (!lease) {
    return std::make_error_code(std::errc::resource_unavailable_try_again);
  }

  offer = {.uri = std::move(uri), .reader = std::move(lease)};
  return {};
}

}  // namespace

std::error_code RpcEndpoint::Export(const PublishedSnapshot& snapshot, std::string_view advertised_address,
                                    SnapshotExport& offer, std::shared_ptr<const SnapshotRateLimit> rate_limit) {
  return OfferSnapshot(
      impl_->routes, advertised_address,
      [&](int64_t id, auto& ec) {
        return SnapshotFiles::Open(snapshot.directory, {.reader_id = id, .rate_limit = std::move(rate_limit)}, ec);
      },
      offer);
}

std::error_code RpcEndpoint::Export(const SnapshotManifest& manifest, SnapshotFiles::OpenPayload open,
                                    std::string_view advertised_address, SnapshotExport& offer,
                                    std::shared_ptr<const SnapshotRateLimit> rate_limit) {
  return OfferSnapshot(
      impl_->routes, advertised_address,
      [&](int64_t id, auto& ec) {
        return SnapshotFiles::Open(manifest, std::move(open), {.reader_id = id, .rate_limit = std::move(rate_limit)},
                                   ec);
      },
      offer);
}

}  // namespace quorumkit::braft
