#include <braft/cli.h>
#ifdef QUORUMKIT_BRAFT_ROUTE_TABLE
#include <braft/route_table.h>
#endif
#include <brpc/channel.h>
#include <brpc/closure_guard.h>
#include <brpc/controller.h>
#include <brpc/server.h>
#include <butil/fd_guard.h>

#include <array>
#include <atomic>
#include <cassert>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <future>
#include <iostream>
#include <memory>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "../legacy/services.hpp"
#include "cli.pb.h"
#include "quorumkit/braft/cli_client.hpp"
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

struct Listener {
  std::unique_ptr<brpc::Server> server;
  butil::EndPoint address;
};

template <typename Register>
Listener Listen(Register register_services) {
  for (int attempt = 0; attempt < 5; ++attempt) {
    butil::EndPoint address;
    assert(butil::str2endpoint("127.0.0.1:0", &address) == 0);
    auto server = std::make_unique<brpc::Server>();
    {
      const butil::fd_guard socket(butil::tcp_listen(address));
      assert(socket >= 0 && butil::get_local_side(socket, &address) == 0);
      register_services(*server, address);
    }

    // Service registration needs the address before brpc starts listening.
    // An outgoing connection can take the port between these two binds.
    brpc::ServerOptions options;
    options.has_builtin_services = false;
    if (server->Start(address, &options) == 0) {
      return {std::move(server), address};
    }

    assert(errno == EADDRINUSE);
  }

  std::abort();
}

void CheckCliServices() {
  const auto permit_cli = std::make_shared<std::atomic<bool>>(false);
  auto [server, address] = Listen([&](brpc::Server& server, const butil::EndPoint& address) {
    assert(
        !compat::AttachNodeServices(server, address,
                                    {.authorize = [](auto, const auto&) { return false; },
                                     .authorize_cli = [permit_cli](auto, const auto&) { return permit_cli->load(); }}));
    assert(server.FindServiceByFullName("braft.CliService"));
  });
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
    braft::Configuration voters;
    voters.add_peer(peer);
    braft::cli::CliOptions cli;
    cli.timeout_ms = 2000;
    cli.max_retry = 0;
    assert(braft::cli::change_peers("visible", voters, voters, cli).error_code() == EACCES);
    assert(braft::cli::reset_peer("visible", peer, {}, cli).error_code() == EINVAL);
    assert(braft::cli::reset_peer("visible", peer, voters, cli).error_code() == EACCES);

#ifdef QUORUMKIT_BRAFT_ROUTE_TABLE
    braft::PeerId cached;
    assert(braft::rtb::update_configuration("visible", peer.to_string()) == 0);
    assert(braft::rtb::select_leader("visible", &cached) == 1);
    assert(braft::rtb::refresh_leader("visible", 2000).error_code() == EACCES);
    assert(braft::rtb::select_leader("visible", &cached) == 1);
#endif

    permit_cli->store(true);
#ifdef QUORUMKIT_BRAFT_ROUTE_TABLE
    assert(braft::rtb::refresh_leader("visible", 2000).ok());
    assert(braft::rtb::select_leader("visible", &cached) == 0 && cached == peer);
    assert(braft::rtb::remove_group("visible") == 0);
#endif
    assert(braft::cli::change_peers("visible", voters, voters, cli).ok());
    assert(braft::cli::reset_peer("visible", peer, voters, cli).error_code() == EOPNOTSUPP);
    assert(braft::cli::reset_peer("hidden", peer, voters, cli).error_code() == ENOENT);
    assert(braft::cli::transfer_leader("visible", voters, peer, cli).ok());
    assert(braft::cli::change_peers("hidden", voters, voters, cli).error_code() == ENOENT);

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

  server->Stop(0);
  server->Join();
  server->ClearServices();
  std::filesystem::remove_all(root);
}

class DropResetReply final : public google::protobuf::Service {
 public:
  const google::protobuf::ServiceDescriptor* GetDescriptor() override { return schema_->GetDescriptor(); }

  const google::protobuf::Message& GetRequestPrototype(
      const google::protobuf::MethodDescriptor* method) const override {
    return schema_->GetRequestPrototype(method);
  }

  const google::protobuf::Message& GetResponsePrototype(
      const google::protobuf::MethodDescriptor* method) const override {
    return schema_->GetResponsePrototype(method);
  }

  void CallMethod(const google::protobuf::MethodDescriptor* method, google::protobuf::RpcController* controller,
                  const google::protobuf::Message*, google::protobuf::Message*,
                  google::protobuf::Closure* done) override {
    brpc::ClosureGuard guard(done);
    assert(method->name() == "reset_peer");
    if (++calls == 1) {
      auto& rpc = *static_cast<brpc::Controller*>(controller);
      if (close_connection) {
        rpc.CloseConnection("Lost reply after reset");
      } else {
        rpc.SetFailed(ENODATA, "No reply after reset");
      }
    }
  }

  std::atomic<int> calls{0};
  std::atomic<bool> close_connection{true};

 private:
  std::unique_ptr<google::protobuf::Service> schema_ =
      compat::MakeAddressedCliRpcService([](auto, const auto&, auto, auto) { std::abort(); });
};

void DoNotRetryReset() {
  DropResetReply service;
  auto [server, address] = Listen([&](brpc::Server& server, const butil::EndPoint&) {
    assert(server.AddService(&service, brpc::SERVER_DOESNT_OWN_SERVICE) == 0);
  });
  const braft::PeerId peer(address, 7);
  brpc::Channel channel;
  brpc::ChannelOptions channel_options;
  channel_options.protocol = "baidu_std";
  channel_options.connection_type = "short";
  channel_options.timeout_ms = 2000;
  channel_options.max_retry = 2;
  assert(channel.Init(address, &channel_options) == 0);
  const compat::CliClient client(channel, "reset", peer.to_string());
  const std::array voters{peer.to_string()};
  const auto error = client.ResetVoters(voters);
  assert(error && service.calls == 1);

  service.calls = 0;
  service.close_connection = false;
  braft::cli::CliOptions options;
  options.timeout_ms = 2000;
  options.max_retry = 2;
  const auto status = braft::cli::reset_peer("reset", peer, braft::Configuration(std::vector{peer}), options);
  assert(status.error_code() == ENODATA && service.calls == 1);

  server->Stop(0);
  server->Join();
}

void RejectInvalidLeaderId() {
  std::error_code ec;
  auto endpoint = compat::RpcEndpoint::Listen(
      "127.0.0.1:0", 2, [](auto, const auto&) { return false; }, ec, [](auto, const auto&) { return true; });
  assert(endpoint && !ec);

  const braft::PeerId seed(endpoint->Address() + ":7");
  auto route = endpoint->Register(
      "peers", seed.to_string(), [](auto, auto, auto) { assert(false); }, ec,
      [] { return std::string("127.0.0.1:9000:not-an-index"); });
  assert(route && !ec);
  const braft::Configuration voters(std::vector{seed});
  braft::cli::CliOptions options;
  options.timeout_ms = 2000;
  options.max_retry = 0;
  assert(braft::cli::transfer_leader("peers", voters, seed, options).error_code() == EPROTO);
}

#ifdef QUORUMKIT_BRAFT_ROUTE_TABLE
void RejectStaleRouteRefresh() {
  std::error_code ec;
  auto endpoint = compat::RpcEndpoint::Listen(
      "127.0.0.1:0", 2, [](auto, const auto&) { return false; }, ec, [](auto, const auto&) { return true; });
  assert(endpoint && !ec);

  const braft::PeerId seed(endpoint->Address() + ":7");
  const braft::PeerId replacement(endpoint->Address() + ":8");
  auto route = endpoint->Register(
      "peers", seed.to_string(), [](auto, auto, auto) { assert(false); }, ec,
      [&] {
        const braft::Configuration voters(std::vector{replacement});
        assert(braft::rtb::update_configuration("peers", voters) == 0);
        return seed.to_string();
      });
  assert(route && !ec);
  assert(braft::rtb::update_configuration("peers", seed.to_string()) == 0);
  assert(braft::rtb::refresh_leader("peers", 2000).error_code() == EAGAIN);
  braft::PeerId cached;
  assert(braft::rtb::select_leader("peers", &cached) == 1);
  assert(braft::rtb::remove_group("peers") == 0);
}
#endif

int StockCall(int argc, char** argv) {
  assert(argc == 5 || argc == 6);
  const std::string_view command = argv[1];
  const braft::GroupId group = argv[2];
  const braft::PeerId source(argv[3]);
  const braft::PeerId peer(argv[4]);
  braft::cli::CliOptions options;
  options.timeout_ms = 5000;
  options.max_retry = 0;
  const braft::Configuration voters(std::vector{source});
  butil::Status status;
  if (command == "add") {
    status = braft::cli::add_peer(group, voters, peer, options);
  } else if (command == "remove") {
    status = braft::cli::remove_peer(group, voters, peer, options);
  } else if (command == "change") {
    assert(argc == 6);
    status = braft::cli::change_peers(group, voters, braft::Configuration(std::vector{peer, braft::PeerId(argv[5])}),
                                      options);
  } else if (command == "transfer") {
    status = braft::cli::transfer_leader(group, voters, peer, options);
  } else if (command == "reset") {
    status = braft::cli::reset_peer(group, source, braft::Configuration(std::vector{peer}), options);
  } else {
    assert(command == "snapshot");
    status = braft::cli::snapshot(group, peer, options);
  }

  if (!status.ok()) {
    std::cerr << status.error_str() << '\n';
  }

  return status.ok() ? 0 : 1;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc != 1) {
    return StockCall(argc, argv);
  }

  namespace legacy = quorumkit::braft::legacy;
  auto [server, address] = Listen([](brpc::Server& server, const butil::EndPoint& address) {
    assert(braft::add_service(nullptr, address) == -1 && errno == EINVAL);
    assert(braft::add_service(&server, "invalid address") == -1 && errno == EINVAL);
    assert(braft::add_service(&server, address.port) == 0);
    assert(server.FindServiceByFullName("braft.RaftService"));
    assert(server.FindServiceByFullName("braft.FileService"));
    assert(!server.FindServiceByFullName("braft.CliService"));

    brpc::Server duplicate;
    assert(braft::add_service(&duplicate, address.port) == -1 && errno == EADDRINUSE);
  });
  auto runtime = legacy::FindRuntime(address);
  assert(runtime && runtime->Address() == butil::endpoint2str(address).c_str());

  std::weak_ptr runtime_lifetime = runtime;
  runtime.reset();
  assert(!runtime_lifetime.expired());
  server->Stop(0);
  server->Join();
  server->ClearServices();
  assert(runtime_lifetime.expired() && !legacy::FindRuntime(address));

  const auto exact = butil::endpoint2str(address);
  brpc::Server reopened;
  assert(braft::add_service(&reopened, exact.c_str()) == 0);
  assert(legacy::FindRuntime(address));
  reopened.ClearServices();
  assert(!legacy::FindRuntime(address));

  CheckCliServices();
  DoNotRetryReset();
  RejectInvalidLeaderId();
#ifdef QUORUMKIT_BRAFT_ROUTE_TABLE
  RejectStaleRouteRefresh();
#endif
}
