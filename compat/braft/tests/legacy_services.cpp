#include <braft/cli.h>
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
#include "authenticator.hpp"
#include "cli.pb.h"
#include "quorumkit/braft/cli_client.hpp"
#include "quorumkit/braft/hard_state.hpp"
#include "quorumkit/braft/node_services.hpp"
#include "request_vote.pb.h"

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
Listener Listen(Register register_services, const brpc::Authenticator* authenticator = nullptr) {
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
    options.auth = authenticator;
    if (server->Start(address, &options) == 0) {
      return {std::move(server), address};
    }

    assert(errno == EADDRINUSE);
  }

  std::abort();
}

void RejectRegistrationWithoutPolicy() {
  brpc::Server server;
  butil::EndPoint address;
  assert(butil::str2endpoint("127.0.0.1:8100", &address) == 0);

  assert(braft::add_service(nullptr, address) == -1 && errno == EINVAL);
  assert(braft::add_service(&server, "invalid address") == -1 && errno == EINVAL);
  assert(braft::add_service(&server, 0) == -1 && errno == EINVAL);
  assert(braft::add_service(&server, 65536) == -1 && errno == EINVAL);

  assert(braft::add_service(&server, address) == -1 && errno == EACCES);
  assert(braft::add_service(&server, address.port) == -1 && errno == EACCES);
  assert(braft::add_service(&server, "127.0.0.1:8100") == -1 && errno == EACCES);
  assert(compat::AttachNodeServices(server, address, {}) == std::errc::invalid_argument);

  assert(!server.FindServiceByFullName("braft.RaftService"));
  assert(!server.FindServiceByFullName("braft.FileService"));
  assert(!server.FindServiceByFullName("braft.CliService"));
  assert(!compat::legacy::FindRuntime(address));
}

template <typename Message>
std::pair<std::error_code, compat::RpcPacket> Call(brpc::Channel& channel, compat::RpcMethod method,
                                                   const Message& message) {
  compat::RpcPacket request;
  assert(message.SerializeToString(&request.body));

  using Reply = std::pair<std::error_code, compat::RpcPacket>;
  auto promise = std::make_shared<std::promise<Reply>>();
  auto result = promise->get_future();
  compat::SendRpc(channel, method, std::move(request),
                  [promise](auto ec, auto response) { promise->set_value({ec, std::move(response)}); });
  assert(result.wait_for(5s) == std::future_status::ready);
  return result.get();
}

void CheckVoteService() {
  using compat::test::TestAuthenticator;
  auto north = std::make_shared<TestAuthenticator>("first");
  TestAuthenticator south("second");

  // Both voter IDs name one listener. Only the south office can ask for a
  // vote under its own ID. Check the complete route at the north office.
  auto [server, address] = Listen(
      [&](brpc::Server& listener, const butil::EndPoint& at) {
        const auto source = braft::PeerId(at, 8).to_string();
        const auto target = braft::PeerId(at, 7).to_string();
        const auto allow = [source, target](auto method, const auto& from) {
          return method == compat::RpcMethod::kRequestVote && from.authenticated_user == "second" &&
                 from.group == "registry" && from.sender == source && from.recipient == target;
        };
        assert(!compat::AttachNodeServices(listener, at, {.authorize = allow, .client_authenticator = north}));
      },
      north.get());

  auto pattern = (std::filesystem::temp_directory_path() / "quorumkit-braft-vote.XXXXXX").string();
  assert(mkdtemp(pattern.data()));
  const std::filesystem::path root = pattern;
  const braft::PeerId voter(address, 7);
  const braft::PeerId candidate(address, 8);
  {
    App app;
    braft::NodeOptions options;
    options.fsm = &app;
    options.log_uri = "local://" + (root / "log").string();
    options.raft_meta_uri = "local://" + (root / "raft_meta").string();
    options.initial_conf.add_peer(voter);
    options.initial_conf.add_peer(candidate);
    options.election_timeout_ms = 10000;
    braft::Node node("registry", voter);
    assert(node.init(options) == 0);

    const auto connect = [&](brpc::Channel& channel, const brpc::Authenticator* user) {
      brpc::ChannelOptions channel_options;
      channel_options.auth = user;
      channel_options.protocol = "baidu_std";
      channel_options.timeout_ms = 2000;
      channel_options.max_retry = 0;
      assert(channel.Init(address, &channel_options) == 0);
    };
    brpc::Channel first, second;
    connect(first, north.get());
    connect(second, &south);

    wire::RequestVoteRequest vote;
    vote.set_group_id("registry");
    vote.set_server_id(candidate.to_string());
    vote.set_peer_id(voter.to_string());
    vote.set_last_log_index(0);
    vote.set_last_log_term(0);
    vote.set_term(9);
    assert(Call(first, compat::RpcMethod::kRequestVote, vote).first == std::errc::permission_denied);
    assert(Call(second, compat::RpcMethod::kPreVote, vote).first == std::errc::permission_denied);

    // A refused call in term 9 must not change the disk. Term 8 still
    // has a vote available for the authorized caller.
    vote.set_term(8);
    const auto [error, reply] = Call(second, compat::RpcMethod::kRequestVote, vote);
    wire::RequestVoteResponse response;
    assert(!error && response.ParseFromString(reply.body));
    assert(response.granted() && response.term() == 8);
    node.shutdown(nullptr);
    node.join();
  }

  compat::HardState disk;
  assert(!compat::LoadHardState(root / "raft_meta", disk));
  assert(disk.term == 8 && disk.voted_for == candidate.to_string());

  server->Stop(0);
  server->Join();
  server->ClearServices();
  std::filesystem::remove_all(root);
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

    wire::GetLeaderRequest query;
    query.set_group_id("visible");
    assert(Call(channel, compat::RpcMethod::kGetLeader, query).first == std::errc::permission_denied);
    braft::Configuration voters;
    voters.add_peer(peer);
    braft::cli::CliOptions cli;
    cli.timeout_ms = 2000;
    cli.max_retry = 0;
    assert(braft::cli::change_peers("visible", voters, voters, cli).error_code() == EACCES);
    assert(braft::cli::reset_peer("visible", peer, {}, cli).error_code() == EINVAL);
    assert(braft::cli::reset_peer("visible", peer, voters, cli).error_code() == EACCES);

    permit_cli->store(true);
    assert(braft::cli::change_peers("visible", voters, voters, cli).ok());
    assert(braft::cli::reset_peer("visible", peer, voters, cli).error_code() == EOPNOTSUPP);
    assert(braft::cli::reset_peer("hidden", peer, voters, cli).error_code() == ENOENT);
    assert(braft::cli::transfer_leader("visible", voters, peer, cli).ok());
    assert(braft::cli::change_peers("hidden", voters, voters, cli).error_code() == ENOENT);

    const auto [ec, response] = Call(channel, compat::RpcMethod::kGetLeader, query);
    wire::GetLeaderResponse leader;
    assert(!ec && leader.ParseFromString(response.body) && leader.leader_id() == peer.to_string());

    query.set_group_id("hidden");
    assert(Call(channel, compat::RpcMethod::kGetLeader, query).first == std::errc::no_such_file_or_directory);

    wire::SnapshotRequest snapshot;
    snapshot.set_group_id("hidden");
    snapshot.set_peer_id(peer.to_string());
    assert(Call(channel, compat::RpcMethod::kCaptureSnapshot, snapshot).first == std::errc::no_such_file_or_directory);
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
  RejectRegistrationWithoutPolicy();

  const compat::LiveRuntime::Options options{.listen = {}, .authorize = [](auto, const auto&) { return false; }};
  auto [server, address] = Listen([&](brpc::Server& server, const butil::EndPoint& address) {
    assert(!compat::AttachNodeServices(server, address, options));
    assert(server.FindServiceByFullName("braft.RaftService"));
    assert(server.FindServiceByFullName("braft.FileService"));
    assert(!server.FindServiceByFullName("braft.CliService"));

    brpc::Server duplicate;
    assert(compat::AttachNodeServices(duplicate, address, options) == std::errc::address_in_use);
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

  brpc::Server reopened;
  assert(!compat::AttachNodeServices(reopened, address, options));
  assert(legacy::FindRuntime(address));
  reopened.ClearServices();
  assert(!legacy::FindRuntime(address));

  CheckVoteService();
  CheckCliServices();
  DoNotRetryReset();
  RejectInvalidLeaderId();
}
