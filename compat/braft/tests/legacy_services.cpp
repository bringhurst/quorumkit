#include <braft/raft.h>
#include <brpc/channel.h>
#include <brpc/server.h>
#include <butil/fd_guard.h>

#include <atomic>
#include <cassert>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <future>
#include <memory>
#include <string_view>
#include <thread>
#include <utility>

#include "../legacy/services.hpp"
#include "cli.pb.h"
#include "quorumkit/braft/node_services.hpp"

namespace {

namespace compat = quorumkit::braft;
namespace wire = quorumkit::compat::wire;
using namespace std::chrono_literals;

class App final : public braft::StateMachine {
 public:
  void on_apply(braft::Iterator& records) override {
    while (records.valid()) {
      records.next();
    }
  }
};

void CheckCliServices(brpc::Server& server, const butil::EndPoint& address) {
  const auto permit_cli = std::make_shared<std::atomic<bool>>(false);
  assert(
      !compat::AttachNodeServices(server, address,
                                  {.authorize = [](auto, const auto&) { return false; },
                                   .authorize_cli = [permit_cli](auto, const auto&) { return permit_cli->load(); }}));
  assert(server.FindServiceByFullName("braft.CliService"));

  brpc::ServerOptions server_options;
  server_options.has_builtin_services = false;
  assert(server.Start(address, &server_options) == 0);
  auto pattern = (std::filesystem::temp_directory_path() / "quorumkit-braft-cli.XXXXXX").string();
  assert(mkdtemp(pattern.data()));
  const std::filesystem::path root = pattern;
  const braft::PeerId peer(address, 0);
  const auto options = [&](std::string_view group, App& app, bool disable_cli) {
    const auto directory = root / group;
    braft::NodeOptions result;
    result.fsm = &app;
    result.log_uri = "local://" + (directory / "log").string();
    result.raft_meta_uri = "local://" + (directory / "raft_meta").string();
    result.election_timeout_ms = 100;
    result.initial_conf.add_peer(peer);
    result.disable_cli = disable_cli;
    return result;
  };

  {
    App visible_app;
    App hidden_app;
    braft::Node visible("visible", peer);
    braft::Node hidden("hidden", peer);
    assert(visible.init(options("visible", visible_app, false)) == 0);
    assert(hidden.init(options("hidden", hidden_app, true)) == 0);
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    while (!visible.is_leader() || !hidden.is_leader()) {
      assert(std::chrono::steady_clock::now() < deadline);
      std::this_thread::sleep_for(10ms);
    }

    brpc::Channel channel;
    brpc::ChannelOptions channel_options;
    channel_options.protocol = "baidu_std";
    assert(channel.Init(address, &channel_options) == 0);
    const auto call = [&](compat::RpcMethod method, const auto& message) {
      compat::RpcPacket request;
      assert(message.SerializeToString(&request.body));
      using Reply = std::pair<std::error_code, compat::RpcPacket>;
      auto promise = std::make_shared<std::promise<Reply>>();
      auto result = promise->get_future();
      compat::SendRpc(channel, method, std::move(request),
                      [promise](auto ec, auto response) { promise->set_value({ec, std::move(response)}); });
      assert(result.wait_for(5s) == std::future_status::ready);
      return result.get();
    };

    wire::GetLeaderRequest query;
    query.set_group_id("visible");
    assert(call(compat::RpcMethod::kGetLeader, query).first == std::errc::permission_denied);
    permit_cli->store(true);

    const auto [ec, response] = call(compat::RpcMethod::kGetLeader, query);
    wire::GetLeaderResponse leader;
    assert(!ec && leader.ParseFromString(response.body) && leader.leader_id() == peer.to_string());

    query.set_group_id("hidden");
    assert(call(compat::RpcMethod::kGetLeader, query).first == std::errc::no_such_file_or_directory);

    wire::SnapshotRequest snapshot;
    snapshot.set_group_id("hidden");
    snapshot.set_peer_id(peer.to_string());
    assert(call(compat::RpcMethod::kCaptureSnapshot, snapshot).first == std::errc::no_such_file_or_directory);
  }

  server.Stop(0);
  server.Join();
  server.ClearServices();
  std::filesystem::remove_all(root);
}

}  // namespace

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
  duplicate.ClearServices();
  assert(!legacy::FindRuntime(address));

  CheckCliServices(duplicate, address);
}
