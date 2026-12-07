#include <braft/raft.h>
#include <brpc/server.h>
#include <butil/fd_guard.h>

#include <cassert>
#include <cerrno>

#include "../legacy/services.hpp"

int main() {
  namespace legacy = quorumkit::braft::legacy;
  butil::EndPoint address;
  assert(butil::str2endpoint("127.0.0.1:0", &address) == 0);
  {
    const butil::fd_guard socket(butil::tcp_listen(address));
    assert(socket >= 0 && butil::get_local_side(socket, &address) == 0);
  }

  brpc::Server server;
  assert(braft::add_service(nullptr, address) == -1 && errno == EINVAL);
  assert(braft::add_service(&server, "invalid address") == -1 && errno == EINVAL);
  assert(braft::add_service(&server, address.port) == 0);
  assert(server.FindServiceByFullName("braft.RaftService"));
  assert(server.FindServiceByFullName("braft.FileService"));
  assert(!server.FindServiceByFullName("braft.CliService"));

  brpc::Server duplicate;
  assert(braft::add_service(&duplicate, address.port) == -1 && errno == EADDRINUSE);

  brpc::ServerOptions options;
  options.has_builtin_services = false;
  assert(server.Start(address, &options) == 0);
  auto runtime = legacy::FindRuntime(address);
  assert(runtime && runtime->Address() == butil::endpoint2str(address).c_str());

  std::weak_ptr runtime_lifetime = runtime;
  runtime.reset();
  assert(!runtime_lifetime.expired());
  server.Stop(0);
  server.Join();
  server.ClearServices();
  assert(runtime_lifetime.expired() && !legacy::FindRuntime(address));

  const auto exact = butil::endpoint2str(address);
  assert(braft::add_service(&duplicate, exact.c_str()) == 0);
  assert(legacy::FindRuntime(address));
}
