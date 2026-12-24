#include "stock_fixture.hpp"

namespace stock_test {

void AttachListener() {
  const auto authorize = [](auto, const auto& address) { return address.remote_ip == "127.0.0.1"; };
  std::error_code error;
  {
    auto files = compat::MakeFileRpcService([](auto, auto, auto done) { done({}, {}); });
    brpc::Server server;
    Require(files && server.AddService(files.get(), brpc::SERVER_DOESNT_OWN_SERVICE) == 0, "reserve the file service");
    Require(!compat::RpcEndpoint::Attach(server, authorize, error) && error, "reject a service name conflict");
    Require(!server.FindServiceByFullName("braft.RaftService") &&
                server.FindServiceByFullName("braft.FileService") == files.get(),
            "undo only the new service registrations");
  }

  TempDirectory root;
  brpc::Server server;
  auto runtime =
      compat::LiveRuntime::Start({.authorize = authorize, .authorize_cli = authorize, .server = &server}, error);
  Check(error, "register QuorumKit on the caller's server");
  Require(!server.IsRunning(), "leave listener startup to the caller");

  brpc::ServerOptions options;
  options.has_builtin_services = false;
  Require(server.Start("127.0.0.1:0", &options) == 0, "start the caller's server");

  const auto address = runtime->Address();
  const auto local = braft::PeerId(address + ":7").to_string();
  Applied applied;
  auto replica =
      compat::LiveReplica::Open(runtime,
                                {.replica = {.data_directory = root.Path(),
                                             .group_id = kGroup,
                                             .local_peer = local,
                                             .snapshot_voters = {.peers = {local}, .old_peers = {}}},
                                 .driver = {.election_timeout_ms = 200, .election_jitter_ms = 0, .heartbeat_ms = 50}},
                                {.apply = [](auto, const auto&) { return std::error_code{}; },
                                 .view = [&](const auto& view) { applied.Observe(view); }},
                                error);
  Check(error, "open a replica on the caller's server");
  (void)applied.WaitForLeader();
  Require(QueryLeader(address, kGroup, local, error) == local && !error, "route a call on the caller's server");

  replica.reset();
  runtime.reset();
  Require(server.IsRunning(), "leave server shutdown to the caller");
  Require(!QueryLeader(address, kGroup, local, error) && error == std::errc::operation_canceled,
          "close routing while the server still runs");
  server.Stop(0);
  server.Join();
}

void RouteSamePeerOnBothAddressFamilies() {
  TempDirectory a_directory;
  TempDirectory b_directory;
  const std::string a = "192.0.2.1:8100:7";
  const std::string b = "192.0.2.2:8100:9";
  std::map<std::string_view, std::vector<std::string>> addresses;
  std::atomic<int> family{AF_UNSPEC};
  std::atomic<bool> received_v4{false};
  std::atomic<bool> received_v6{false};
  std::atomic<bool> b_sent_v4{false};
  std::atomic<bool> b_sent_v6{false};
  const auto resolve = [&](std::string_view group, std::string_view peer) -> std::vector<std::string> {
    if (group != kGroup || !addresses.contains(peer)) {
      return {};
    }

    const auto& pool = addresses.at(peer);
    switch (family.load()) {
      case AF_INET:
        return {pool.front()};
      case AF_INET6:
        return {pool.back()};
      default:
        return pool;
    }
  };
  const auto authorize = [&](auto, const compat::RpcAddress& address) {
    if (address.group != kGroup || (address.sender != a && address.sender != b) ||
        (address.recipient != a && address.recipient != b)) {
      return false;
    }

    const bool v6 = address.remote_ip == "::1";
    const bool v4 = address.remote_ip == "127.0.0.1";
    if (address.recipient == b) {
      if (v6) {
        received_v6 = true;
      } else if (v4) {
        received_v4 = true;
      }
    } else if (address.sender == b) {
      if (v6) {
        b_sent_v6 = true;
      } else if (v4) {
        b_sent_v4 = true;
      }
    }

    return true;
  };
  std::error_code error;
  using OutboundFamily = compat::LiveRuntime::OutboundFamily;
  const auto runtime = [&](OutboundFamily outbound_family) {
    for (int attempt = 0; attempt < 8; ++attempt) {
      auto live = compat::LiveRuntime::Start(
          {.listen = ReserveDualStackAddress(),
           .authorize = authorize,
           .resolve_peer =
               [&, outbound_family](std::string_view group, std::string_view peer) {
                 if (outbound_family == OutboundFamily::kIPv4 && group == kGroup && addresses.contains(peer)) {
                   return addresses.at(peer);
                 }

                 return resolve(group, peer);
               },
           .outbound_family = outbound_family},
          error);
      if (live) {
        return live;
      }
    }

    throw std::system_error(error, "open dual-stack listener");
  };
  auto a_runtime = runtime(OutboundFamily::kAny);
  auto b_runtime = runtime(OutboundFamily::kIPv4);
  const auto loopback = [](const compat::LiveRuntime& live) {
    const auto address = live.Address();
    const auto port = address.substr(address.find_last_of(':'));
    return std::vector<std::string>{"127.0.0.1" + port, "[::1]" + port};
  };
  addresses.emplace(a, loopback(*a_runtime));
  addresses.emplace(b, loopback(*b_runtime));

  Applied leader_applied;
  Applied follower_applied;
  const auto open = [&](const auto& live, const auto& directory, const std::string& peer, Applied& applied,
                        uint32_t election_ms) {
    auto replica = compat::LiveReplica::Open(live,
                                             {.replica = {.data_directory = directory.Path(),
                                                          .group_id = kGroup,
                                                          .local_peer = peer,
                                                          .snapshot_voters = {.peers = {a, b}, .old_peers = {}}},
                                              .driver = {.election_timeout_ms = election_ms,
                                                         .election_jitter_ms = 0,
                                                         .heartbeat_ms = 50,
                                                         .snapshot_address = addresses.at(peer).front()}},
                                             {.apply =
                                                  [&](auto, const auto& entry) {
                                                    if (entry.type == compat::EntryType::kData) {
                                                      applied.Append(entry.payload);
                                                    }
                                                    return std::error_code{};
                                                  },
                                              .load = {},
                                              .capture = {},
                                              .view = [&](const auto& view) { applied.Observe(view); },
                                              .failed = {}},
                                             error);
    Check(error, "open replica with a separate address list");
    return replica;
  };
  auto follower = open(b_runtime, b_directory, b, follower_applied, 3000);
  auto leader = open(a_runtime, a_directory, a, leader_applied, 350);
  const auto term = leader_applied.WaitForLeader();

  family = AF_INET;
  received_v4 = false;
  Submit(*leader, term, "over IPv4");
  follower_applied.WaitForData({"over IPv4"});
  Require(received_v4, "deliver to the same peer over IPv4");

  family = AF_INET6;
  received_v6 = false;
  Submit(*leader, term, "over IPv6");
  follower_applied.WaitForData({"over IPv4", "over IPv6"});
  Require(received_v6, "deliver to the same peer over IPv6");

  RunCommand(
      *leader,
      [&](auto& driver, auto) {
        compat::ReplicaView view;
        if (const auto ec = driver.GetView(view)) {
          return ec;
        }

        return view.voters.peers == std::vector<std::string>{a, b} && view.known_leader == a
                   ? std::error_code{}
                   : std::make_error_code(std::errc::state_not_recoverable);
      },
      "inspect voter identity after routing changes");

  RunCommand(
      *leader, [&](auto& driver, auto now) { return driver.TransferLeadership(now, term, b); },
      "send transfer over IPv6 to an IPv4-only sender");
  const auto next_term = follower_applied.WaitForLeader(term);
  Submit(*follower, next_term, "from the IPv4-only sender");
  leader_applied.WaitForData({"over IPv4", "over IPv6", "from the IPv4-only sender"});
  Require(b_sent_v4 && !b_sent_v6, "initiate new requests only over IPv4");
}

class TestAuthenticator final : public brpc::Authenticator {
 public:
  explicit TestAuthenticator(std::string user) : user_(std::move(user)) {}

  int GenerateCredential(std::string* credential) const override {
    *credential = user_;
    return 0;
  }

  int VerifyCredential(const std::string& credential, const butil::EndPoint&,
                       brpc::AuthContext* context) const override {
    if (credential != "first" && credential != "second") {
      return -1;
    }

    context->set_user(credential);
    return 0;
  }

 private:
  std::string user_;
};

void AuthenticateRaftAndSnapshot() {
  TempDirectory root;
  const auto first_auth = std::make_shared<TestAuthenticator>("first");
  const auto second_auth = std::make_shared<TestAuthenticator>("second");
  brpc::Server first_server;
  brpc::Server second_server;
  std::error_code error;
  const auto authorize_raft = [](std::string user) {
    return [user = std::move(user)](auto method, const auto& address) {
      return address.authenticated_user == user && (method == compat::RpcMethod::kGetFile || address.group == kGroup);
    };
  };

  auto first_runtime = compat::LiveRuntime::Start(
      {.authorize = authorize_raft("second"),
       .authorize_cli = [](auto, const auto& address) { return address.authenticated_user == "second"; },
       .server = &first_server,
       .client_authenticator = first_auth},
      error);
  Check(error, "attach first authenticated runtime");
  auto second_runtime = compat::LiveRuntime::Start(
      {.authorize = authorize_raft("first"), .server = &second_server, .client_authenticator = second_auth}, error);
  Check(error, "attach second authenticated runtime");

  const auto start = [](brpc::Server& server, const brpc::Authenticator* authenticator) {
    brpc::ServerOptions options;
    options.has_builtin_services = false;
    options.auth = authenticator;
    Require(server.Start("127.0.0.1:0", &options) == 0, "start authenticated server");
  };
  start(first_server, first_auth.get());
  start(second_server, second_auth.get());
  const auto first_peer = first_runtime->Address() + ":7";
  const auto second_peer = second_runtime->Address() + ":7";

  const auto apply = [](auto, const auto&) { return std::error_code{}; };
  const auto capture = [](const auto& directory, auto& files) {
    std::ofstream file(directory / "state");
    file << "before snapshot";
    file.close();
    files.push_back({.name = "state", .user_meta = {}, .source = {}, .checksum = {}});
    return file ? std::error_code{} : std::make_error_code(std::errc::io_error);
  };
  Applied first;
  auto leader =
      compat::LiveReplica::Open(first_runtime,
                                {.replica = {.data_directory = root.Path() / "first",
                                             .group_id = kGroup,
                                             .local_peer = first_peer,
                                             .snapshot_voters = {.peers = {first_peer}, .old_peers = {}}},
                                 .driver = {.election_timeout_ms = 400, .election_jitter_ms = 0, .heartbeat_ms = 60}},
                                {.apply = apply,
                                 .load = {},
                                 .capture = capture,
                                 .view = [&](const auto& view) { first.Observe(view); },
                                 .failed = {}},
                                error);
  Check(error, "open first authenticated replica");
  const auto term = first.WaitForLeader();

  const auto connect = [&](brpc::Channel& channel, const brpc::Authenticator* authenticator) {
    brpc::ChannelOptions options;
    options.protocol = "baidu_std";
    options.timeout_ms = 2000;
    options.max_retry = 0;
    options.auth = authenticator;
    Require(channel.Init(first_runtime->Address().c_str(), &options) == 0, "connect to authenticated CLI");
  };

  brpc::Channel anonymous;
  connect(anonymous, nullptr);
  std::string known_leader;
  Require(compat::CliClient(anonymous, kGroup, first_peer).GetLeader(known_leader).value() == brpc::ERPCAUTH &&
              known_leader.empty(),
          "reject a CLI call without credentials");

  brpc::Channel denied;
  connect(denied, first_auth.get());
  Require(compat::CliClient(denied, kGroup, first_peer).CaptureSnapshot() == std::errc::permission_denied,
          "deny a verified user without CLI permission");

  brpc::Channel allowed;
  connect(allowed, second_auth.get());
  const compat::CliClient client(allowed, kGroup, first_peer);
  Check(client.GetLeader(known_leader), "query the leader through an authenticated channel");
  Require(known_leader == first_peer, "report the full leader ID");
  Require(client.AddVoter("") == std::errc::invalid_argument, "reject an empty voter ID");

  Submit(*leader, term, "before snapshot");
  Check(client.CaptureSnapshot(), "publish a snapshot through the authenticated CLI");

  Applied second;
  auto learner = compat::LiveReplica::Open(second_runtime,
                                           {.replica = {.data_directory = root.Path() / "second",
                                                        .group_id = kGroup,
                                                        .local_peer = second_peer,
                                                        .snapshot_voters = {.peers = {}, .old_peers = {}}}},
                                           {.apply =
                                                [&](auto, const auto& entry) {
                                                  if (entry.type == compat::EntryType::kData) {
                                                    second.Append(entry.payload);
                                                  }

                                                  return std::error_code{};
                                                },
                                            .load =
                                                [&](const auto& directory, const auto&) {
                                                  std::ifstream file(directory / "state");
                                                  if (!file) {
                                                    return std::make_error_code(std::errc::io_error);
                                                  }

                                                  second.Append(std::string(std::istreambuf_iterator<char>{file}, {}));
                                                  return std::error_code{};
                                                },
                                            .capture = {},
                                            .view = {},
                                            .failed = {}},
                                           error);
  Check(error, "open authenticated learner");
  Check(client.AddVoter(second_peer), "add the authenticated learner through the CLI");
  Submit(*leader, term, "after snapshot");
  second.WaitForData({"before snapshot", "after snapshot"});

  learner.reset();
  leader.reset();
  second_runtime.reset();
  first_runtime.reset();
  second_server.Stop(0);
  first_server.Stop(0);
  second_server.Join();
  first_server.Join();
}

void ReserveRouteBeforePrepare() {
  TempDirectory root;
  std::error_code error;
  auto runtime =
      compat::LiveRuntime::Start({.listen = "127.0.0.1:0", .authorize = [](auto, const auto&) { return true; }}, error);
  Check(error, "start a listener for the opening replica");
  const auto local = braft::PeerId(runtime->Address() + ":7").to_string();
  const auto sender = braft::PeerId("127.0.0.1:7:7").to_string();
  const compat::LiveReplica::Options options{.replica = {.data_directory = root.Path() / "first",
                                                         .group_id = kGroup,
                                                         .local_peer = local,
                                                         .snapshot_voters = {.peers = {sender}, .old_peers = {}}}};
  const auto apply = [](auto, const auto&) { return std::error_code{}; };

  auto preparing = std::make_shared<std::promise<void>>();
  auto entered = preparing->get_future();
  std::promise<void> release;
  auto failed = std::async(std::launch::async, [&, gate = release.get_future().share()] {
    std::error_code ec;
    auto replica = compat::LiveReplica::Open(runtime, options,
                                             {.apply = apply,
                                              .prepare =
                                                  [preparing, gate] {
                                                    preparing->set_value();
                                                    (void)gate.wait_for(kWait);
                                                    return std::make_error_code(std::errc::io_error);
                                                  }},
                                             ec);
    Require(!replica, "fail open when application prepare fails");
    return ec;
  });
  Require(entered.wait_for(kWait) == std::future_status::ready, "wait for application preparation");

  brpc::Channel channel;
  brpc::ChannelOptions client;
  client.protocol = "baidu_std";
  client.max_retry = 0;
  client.timeout_ms = 2000;
  Require(channel.Init(runtime->Address().c_str(), &client) == 0, "connect to the opening replica");
  braft::AppendEntriesRequest append;
  append.set_group_id(kGroup);
  append.set_server_id(sender);
  append.set_peer_id(local);
  append.set_term(5);
  append.set_prev_log_term(0);
  append.set_prev_log_index(0);
  append.set_committed_index(0);
  auto done = std::make_shared<std::promise<std::error_code>>();
  auto reply = done->get_future();
  compat::SendRpc(channel, compat::RpcMethod::kAppendEntries, {.body = append.SerializeAsString(), .attachment = {}},
                  [done](auto ec, auto) { done->set_value(ec); });
  const auto ready = reply.wait_for(kWait);
  release.set_value();
  Require(ready == std::future_status::ready && reply.get() == std::errc::no_buffer_space,
          "reject Raft requests before application preparation finishes");
  Require(failed.get() == std::errc::io_error, "return the prepare error");

  auto first = compat::LiveReplica::Open(runtime, options, {.apply = apply}, error);
  Check(error, "reopen the same route and stores after failed preparation");
  auto other = options;
  other.replica.data_directory = root.Path() / "second";
  auto duplicate = compat::LiveReplica::Open(runtime, other, {.apply = apply}, error);
  Require(!duplicate && error == std::errc::address_in_use, "reject the duplicate route");
  Require(!std::filesystem::exists(other.replica.data_directory), "leave the rejected replica stores untouched");
}

void LimitWaitingRpcBytes() {
  TempDirectory root;
  std::error_code error;
  auto runtime = compat::LiveRuntime::Start(
      {.listen = "127.0.0.1:0",
       .authorize = [](auto, const auto& address) { return address.remote_ip == "127.0.0.1"; }},
      error);
  Check(error, "listen for queued requests");
  const auto local = braft::PeerId(runtime->Address() + ":7").to_string();
  const auto sender = braft::PeerId("127.0.0.1:7:7").to_string();

  braft::AppendEntriesRequest append;
  append.set_group_id(kGroup);
  append.set_server_id(sender);
  append.set_peer_id(local);
  append.set_term(5);
  append.set_prev_log_term(0);
  append.set_prev_log_index(0);
  append.set_committed_index(1);
  auto* entry = append.add_entries();
  entry->set_term(5);
  entry->set_type(braft::ENTRY_TYPE_DATA);
  const std::string payload(1024, 'a');
  entry->set_data_len(payload.size());
  const compat::RpcPacket packet{.body = append.SerializeAsString(), .attachment = payload};

  auto replica = compat::LiveReplica::Open(runtime,
                                           {.replica = {.data_directory = root.Path(),
                                                        .group_id = kGroup,
                                                        .local_peer = local,
                                                        .snapshot_voters = {.peers = {sender, local}, .old_peers = {}}},
                                            .driver = {.election_timeout_ms = 30000, .max_entries_per_append = 1},
                                            .max_queued_rpc_bytes = packet.body.size() + packet.attachment.size()},
                                           {.apply = [](auto, const auto&) { return std::error_code{}; }}, error);
  Check(error, "open replica with room for one packet");

  brpc::Channel channel;
  brpc::ChannelOptions options;
  options.max_retry = 0;
  options.timeout_ms = 15000;
  Require(channel.Init(runtime->Address().c_str(), &options) == 0, "connect to queued replica");

  auto started = std::make_shared<std::promise<void>>();
  auto running = started->get_future();
  std::promise<void> release;
  Require(replica->Post([started, gate = release.get_future().share()](auto&, auto) {
    started->set_value();
    (void)gate.wait_for(kWait);
  }),
          "hold the replica worker");
  Require(running.wait_for(kWait) == std::future_status::ready, "wait for the replica worker");

  auto first = std::make_shared<std::promise<std::error_code>>();
  auto first_reply = first->get_future();
  auto reported = std::make_shared<std::atomic<bool>>(false);
  const auto send = [&] {
    auto done = std::make_shared<std::promise<std::error_code>>();
    auto result = done->get_future();
    compat::SendRpc(channel, compat::RpcMethod::kAppendEntries, packet, [done, reported, first](auto ec, auto) {
      if (!reported->exchange(true)) {
        first->set_value(ec);
      }

      done->set_value(ec);
    });
    return result;
  };
  auto a = send();
  auto b = send();
  const auto early = first_reply.wait_for(kWait);

  // A full queue returns ENOBUFS. Check the route's entry limit first.
  auto* extra = append.add_entries();
  extra->set_term(5);
  extra->set_type(braft::ENTRY_TYPE_NO_OP);

  const compat::RpcPacket oversized{.body = append.SerializeAsString(), .attachment = payload};
  compat::RpcPacket response;
  Require(compat::detail::CallRpc(channel, compat::RpcMethod::kAppendEntries, oversized, response) ==
              std::errc::message_size,
          "reject two entries before queueing the append");

  release.set_value();
  Require(early == std::future_status::ready && first_reply.get() == std::errc::no_buffer_space,
          "reject the excess packet while the worker is busy");
  Require(a.wait_for(kWait) == std::future_status::ready && b.wait_for(kWait) == std::future_status::ready,
          "complete the queued append");
  const auto result_a = a.get();
  const auto result_b = b.get();
  Require(
      (!result_a && result_b == std::errc::no_buffer_space) || (!result_b && result_a == std::errc::no_buffer_space),
      "admit one packet to the queue");

  auto renewed = send();
  Require(renewed.wait_for(kWait) == std::future_status::ready, "reuse the queue budget");
  Check(renewed.get(), "admit another append after the queue drains");
  Require(!QueryLeader(runtime->Address(), kGroup, local, error) && error.value() == brpc::ENOMETHOD,
          "keep the CLI listener disabled by default");
  replica->Join();
}

void ReadOnlyWhenQueueFull() {
  TempDirectory root;
  std::error_code error;
  auto runtime = compat::LiveRuntime::Start(
      {.listen = "127.0.0.1:0", .authorize = [](auto, const auto&) { return false; }}, error);
  Check(error, "listen for replica control");
  const auto local = braft::PeerId(runtime->Address() + ":7").to_string();
  auto replica = compat::LiveReplica::Open(runtime,
                                           {.replica = {.data_directory = root.Path(),
                                                        .group_id = kGroup,
                                                        .local_peer = local,
                                                        .snapshot_voters = {.peers = {local}, .old_peers = {}}},
                                            .driver = {.election_timeout_ms = 30000},
                                            .max_queued = 1},
                                           {.apply = [](auto, const auto&) { return std::error_code{}; }}, error);
  Check(error, "open replica for control");

  auto started = std::make_shared<std::promise<void>>();
  auto running = started->get_future();
  std::promise<void> release;
  Require(replica->Post([started, gate = release.get_future().share()](auto&, auto) {
    started->set_value();
    (void)gate.wait_for(kWait);
  }),
          "hold the replica worker");
  Require(running.wait_for(kWait) == std::future_status::ready, "wait for the replica worker");
  Require(replica->Post([](auto&, auto) {}), "fill the normal queue");
  Require(!replica->Post([](auto&, auto) {}), "refuse another normal command");

  const auto done = std::make_shared<std::promise<bool>>();
  auto result = done->get_future();
  const bool queued =
      replica->SetReadOnly(true, [done](auto ec, bool effective) { done->set_value(!ec && effective); });
  release.set_value();
  Require(queued && result.wait_for(kWait) == std::future_status::ready && result.get(),
          "switch to read-only with a full normal queue");
}

void CloseSnapshotBackendOnStop() {
  class CaptureOnly final : public compat::SnapshotBackend {
   public:
    explicit CaptureOnly(uint64_t& index) : index_(index) {}

    std::error_code Find(std::optional<quorumkit::raft::SnapshotMetadata>& latest) override {
      latest.reset();
      return {};
    }

    quorumkit::raft::SnapshotPublication Capture(const quorumkit::raft::SnapshotMetadata& expected) override {
      index_ = expected.position.index;
      return {.error = {}, .published = true};
    }

    std::error_code Load(const quorumkit::raft::SnapshotMetadata&) override { return Unexpected(); }
    std::error_code Publish(const compat::StagedSnapshot&) override { return Unexpected(); }
    std::error_code Export(const quorumkit::raft::SnapshotMetadata&, compat::SnapshotExport&) override {
      return Unexpected();
    }

   private:
    static std::error_code Unexpected() { return std::make_error_code(std::errc::operation_not_supported); }

    uint64_t& index_;
  };

  TempDirectory root;
  std::error_code error;
  auto runtime =
      compat::LiveRuntime::Start({.listen = "127.0.0.1:0", .authorize = [](auto, const auto&) { return true; }}, error);
  Check(error, "listen for the replica with its own image store");
  const auto local = braft::PeerId(runtime->Address() + ":7").to_string();

  uint64_t index = 0;
  auto backend = std::make_shared<CaptureOnly>(index);
  std::weak_ptr owned = backend;
  Applied applied;
  auto replica = compat::LiveReplica::Open(runtime,
                                           {.replica = {.data_directory = root.Path(),
                                                        .group_id = kGroup,
                                                        .local_peer = local,
                                                        .snapshot_voters = {.peers = {local}, .old_peers = {}}},
                                            .driver = {.election_timeout_ms = 250,
                                                       .election_jitter_ms = 0,
                                                       .heartbeat_ms = 50,
                                                       .snapshot_backend = std::move(backend)}},
                                           {.apply = [](auto, const auto&) { return std::error_code{}; },
                                            .view = [&](const auto& view) { applied.Observe(view); }},
                                           error);
  Check(error, "open a replica with its own image store");
  Submit(*replica, applied.WaitForLeader(), "before custom capture");
  auto done = std::make_shared<std::promise<std::error_code>>();
  auto saved = done->get_future();
  Require(replica->SaveSnapshot([done](auto ec) { done->set_value(ec); }), "queue a custom capture");
  Require(saved.wait_for(kWait) == std::future_status::ready, "finish the custom capture");
  Check(saved.get(), "capture through the image store");
  Require(index == 2, "capture the applied index");

  replica->Join();
  Require(owned.expired(), "release the image store on stop");
}

std::future<std::error_code> ChangeVoters(compat::LiveReplica& replica, uint64_t term, std::vector<std::string> peers) {
  auto done = std::make_shared<std::promise<std::error_code>>();
  auto result = done->get_future();
  Require(replica.ChangeVoters(term, std::move(peers), [done](auto ec) { done->set_value(ec); }), "queue voter change");
  return result;
}

std::error_code VoterChangeResult(std::future<std::error_code> result) {
  Require(result.wait_for(kWait) == std::future_status::ready, "wait for voter change");
  return result.get();
}

void VoterChangeCompletion() {
  TempDirectory root;
  std::error_code error;
  auto runtime =
      compat::LiveRuntime::Start({.listen = "127.0.0.1:0", .authorize = [](auto, const auto&) { return true; }}, error);
  Check(error, "listen for voter changes");
  const auto local = braft::PeerId(runtime->Address() + ":7").to_string();
  const auto absent = braft::PeerId(runtime->Address() + ":8").to_string();

  Applied applied;
  auto replica = compat::LiveReplica::Open(runtime,
                                           {.replica = {.data_directory = root.Path(),
                                                        .group_id = kGroup,
                                                        .local_peer = local,
                                                        .snapshot_voters = {.peers = {local}, .old_peers = {}}},
                                            .driver = {.election_timeout_ms = 250,
                                                       .election_jitter_ms = 0,
                                                       .heartbeat_ms = 50,
                                                       .voter_catchup_timeout_ms = 300}},
                                           {.apply = [](auto, const auto&) { return std::error_code{}; },
                                            .view = [&](const auto& view) { applied.Observe(view); }},
                                           error);
  Check(error, "open a single-voter replica");
  const auto term = applied.WaitForLeader();
  Require(VoterChangeResult(ChangeVoters(*replica, term + 1, {local})) == std::errc::operation_not_permitted,
          "reject a stale term");
  Require(VoterChangeResult(ChangeVoters(*replica, term, {local, absent})) == std::errc::timed_out,
          "end a change when the learner never catches up");
  Check(VoterChangeResult(ChangeVoters(*replica, term, {local})), "keep the original voter after timeout");

  auto done = std::make_shared<std::promise<std::error_code>>();
  auto result = done->get_future();
  Require(replica->Post([&, done](auto&, auto) {
    if (!replica->ChangeVoters(term, {local, absent}, [done](auto ec) { done->set_value(ec); })) {
      done->set_value(std::make_error_code(std::errc::no_buffer_space));
    }

    replica->RequestStop();
  }),
          "queue a voter change and stop");
  Require(VoterChangeResult(std::move(result)) == std::errc::operation_canceled, "finish an active change on stop");
  replica->Join();
  Require(!replica->ChangeVoters(term, {local}, {}), "reject changes after stop");
}

}  // namespace stock_test
