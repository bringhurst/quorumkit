#include <braft/cli.h>
#include <braft/cli.pb.h>
#include <braft/file_service.pb.h>
#include <braft/local_file_meta.pb.h>
#include <braft/raft.h>
#include <braft/raft.pb.h>
#include <braft/snapshot.h>
#include <brpc/authenticator.h>
#include <brpc/channel.h>
#include <brpc/controller.h>
#include <brpc/errno.pb.h>
#include <brpc/server.h>
#include <butil/fd_guard.h>
#include <butil/logging.h>
#include <gflags/gflags.h>
#include <sys/socket.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <iostream>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "../packets.hpp"
#include "../rpc_call.hpp"
#include "child_process.hpp"
#include "quorumkit/braft/cli_client.hpp"
#include "quorumkit/braft/file_pieces.hpp"
#include "quorumkit/braft/hard_state.hpp"
#include "quorumkit/braft/live_replica.hpp"
#include "quorumkit/braft/rpc.hpp"
#include "quorumkit/braft/snapshot_files.hpp"
#include "quorumkit/braft/snapshot_rpc.hpp"

namespace {

using namespace std::chrono_literals;
namespace compat = quorumkit::braft;
using compat::test::RunChild;

constexpr const char* kGroup = "interop";
constexpr auto kWait = 10s;

void Require(bool ok, const char* action) {
  if (!ok) {
    throw std::runtime_error(action);
  }
}

void Check(std::error_code error, const char* action) {
  if (error) {
    throw std::system_error(error, action);
  }
}

void VoteDisruptionWireFields() {
  namespace codec = compat::detail;
  namespace protocol = quorumkit::protocol;
  constexpr auto candidate = "127.0.0.1:8001:0";
  constexpr auto peer = "127.0.0.1:8002:0";
  constexpr auto leader = "127.0.0.1:8003:0";

  const protocol::VoteRequest request{.route = {.group = kGroup, .from = candidate, .to = peer},
                                      .term = 4,
                                      .last_log = {.term = 3, .index = 7},
                                      .disrupted_leader = protocol::LeaderDisruption{.peer = leader, .term = 3}};
  std::string body;
  Check(codec::EncodeVote(request, body), "encode disruption vote");
  braft::RequestVoteRequest stock;
  Require(stock.ParseFromString(body) && stock.has_disrupted_leader(), "read disruption on stock braft");
  const auto& disruption = stock.disrupted_leader();
  Require(disruption.peer_id() == leader && disruption.term() == 3, "check disrupted leader and term");

  protocol::VoteRequest decoded;
  Check(codec::DecodeVote(stock.SerializeAsString(), decoded), "decode stock disruption vote");
  Require(decoded.disrupted_leader && decoded.disrupted_leader->peer == leader && decoded.disrupted_leader->term == 3,
          "check disruption in the typed request");
  stock.clear_disrupted_leader();
  Check(codec::DecodeVote(stock.SerializeAsString(), decoded), "decode vote without disruption");
  Require(!decoded.disrupted_leader, "check optional vote field");

  braft::RequestVoteResponse reply;
  reply.set_term(4);
  reply.set_granted(false);
  reply.set_previous_term(3);
  reply.set_disrupted(false);
  reply.set_rejected_by_lease(true);
  protocol::VoteResponse response;
  Check(codec::DecodeVoteReply(reply.SerializeAsString(), response), "decode stock lease refusal");
  Require(response.previous_term == 3 && response.disrupted == false && response.rejected_by_lease == true,
          "check lease reply fields");
  Check(codec::EncodeVoteReply(response, body), "encode lease refusal");
  Require(reply.ParseFromString(body) && reply.has_previous_term() && reply.previous_term() == 3 &&
              reply.has_disrupted() && !reply.disrupted() && reply.rejected_by_lease(),
          "read lease refusal on stock braft");

  reply.clear_previous_term();
  reply.clear_disrupted();
  reply.clear_rejected_by_lease();
  Check(codec::DecodeVoteReply(reply.SerializeAsString(), response), "decode vote reply without lease fields");
  Require(!response.previous_term && !response.disrupted && !response.rejected_by_lease, "check optional reply fields");
}

void ConflictHintWireField() {
  namespace codec = compat::detail;
  namespace protocol = quorumkit::protocol;
  const protocol::AppendResponse mismatch{
      .term = 4, .success = false, .last_index = 32, .conflict_start = quorumkit::LogPosition{.term = 3, .index = 2}};
  std::string body;
  Check(codec::EncodeAppendReply(mismatch, body), "encode append conflict");
  braft::AppendEntriesResponse stock;
  Require(stock.ParseFromString(body) && stock.term() == 4 && !stock.success() && stock.last_log_index() == 32,
          "stock reply keeps the rejection fields");

  protocol::AppendResponse decoded;
  Check(codec::DecodeAppendReply(body, decoded), "decode append conflict");
  Require(decoded.conflict_start && decoded.conflict_start->term == 3 && decoded.conflict_start->index == 2,
          "decode the conflict term and first index");

  stock.mutable_unknown_fields()->Clear();
  Check(codec::DecodeAppendReply(stock.SerializeAsString(), decoded), "decode stock rejection");
  Require(!decoded.success && !decoded.conflict_start && decoded.last_index == 32, "fall back to the stock last index");

  stock.mutable_unknown_fields()->AddLengthDelimited(1001, "\x08\x03");
  Check(codec::DecodeAppendReply(stock.SerializeAsString(), decoded), "decode incomplete conflict");
  Require(!decoded.conflict_start && !decoded.success, "ignore a hint without an index");
}

void TransferReleaseWireField() {
  namespace codec = compat::detail;
  namespace protocol = quorumkit::protocol;
  constexpr auto leader = "127.0.0.1:8001:0";
  constexpr auto peer = "127.0.0.1:8002:0";

  braft::TimeoutNowRequest stock;
  stock.set_group_id(kGroup);
  stock.set_server_id(leader);
  stock.set_peer_id(peer);
  stock.set_term(4);
  for (const auto field : {std::optional<bool>{}, std::optional{false}, std::optional{true}}) {
    if (field) {
      stock.set_old_leader_stepped_down(*field);
    }

    protocol::TransferRequest request;
    Check(codec::DecodeTransfer({.body = stock.SerializeAsString(), .attachment = {}}, request),
          "decode stock leadership transfer");
    Require(request.old_leader_stepped_down == field, "decode the optional release field");

    compat::RpcPacket encoded;
    Check(codec::EncodeTransfer(request, encoded), "encode leadership transfer");
    braft::TimeoutNowRequest decoded;
    Require(decoded.ParseFromString(encoded.body) && decoded.has_old_leader_stepped_down() == field.has_value() &&
                decoded.old_leader_stepped_down() == field.value_or(false),
            "read the release field on stock braft");

    request.term = std::numeric_limits<uint64_t>::max();
    Require(codec::EncodeTransfer(request, encoded) == std::errc::invalid_argument,
            "reject an unrepresentable transfer term");
  }
}

class TempDirectory {
 public:
  TempDirectory() {
    auto pattern = (std::filesystem::temp_directory_path() / "quorumkit-stock.XXXXXX").string();
    Require(mkdtemp(pattern.data()) != nullptr, "create temporary directory");
    path_ = std::move(pattern);
  }

  ~TempDirectory() {
    std::error_code ignored;
    std::filesystem::remove_all(path_, ignored);
  }

  const std::filesystem::path& Path() const { return path_; }

 private:
  std::filesystem::path path_;
};

class StockServer {
 public:
  explicit StockServer(butil::EndPoint address = {}) : address_(address) {
    if (address_.port != 0) {
      Require(Start(), "listen on braft port");
      return;
    }

    // The stock service needs a concrete endpoint before brpc starts.
    // An outgoing connection can take the port after the probe closes.
    for (int attempt = 0; attempt < 8; ++attempt) {
      Require(butil::str2endpoint("127.0.0.1:0", &address_) == 0, "parse braft listen address");
      {
        const butil::fd_guard socket(butil::tcp_listen(address_));
        Require(socket >= 0 && butil::get_local_side(socket, &address_) == 0, "probe braft listen port");
      }

      if (Start()) {
        return;
      }

      server_.ClearServices();
    }

    Require(false, "listen on a free braft port");
  }

  ~StockServer() {
    server_.Stop(0);
    server_.Join();
  }

  braft::PeerId Peer() const { return braft::PeerId(address_, 7); }

 private:
  bool Start() {
    Require(braft::add_service(&server_, address_) == 0, "register stock braft services");
    Require(server_.FindServiceByFullName("braft.RaftService") != nullptr, "register services on the selected port");

    brpc::ServerOptions options;
    options.has_builtin_services = false;
    return server_.Start(address_, &options) == 0;
  }

  brpc::Server server_;
  butil::EndPoint address_;
};

class Applied {
 public:
  void Append(std::string data) {
    std::scoped_lock lock(mutex_);
    data_.push_back(std::move(data));
    ready_.notify_all();
  }

  void Leader(uint64_t term) {
    std::scoped_lock lock(mutex_);
    term_ = term;
    ready_.notify_all();
  }

  uint64_t WaitForLeader(uint64_t previous_term = 0) {
    std::unique_lock lock(mutex_);
    Require(ready_.wait_for(lock, kWait, [&] { return term_ > previous_term; }), "wait for leader in a new term");
    return term_;
  }

  void Observe(const compat::ReplicaView& view) {
    std::scoped_lock lock(mutex_);
    if (view.leader_ready) {
      term_ = view.status.hard_state.term;
    }

    two_voters_ = !view.changing_voters && view.voters.peers.size() == 2 && view.configuration_index <= view.applied;
    read_only_ = view.read_only;
    ready_.notify_all();
  }

  void WaitForTwoVoters() {
    std::unique_lock lock(mutex_);
    Require(ready_.wait_for(lock, kWait, [&] { return two_voters_; }), "commit two-voter configuration");
  }

  void WaitForReadOnly(bool expected) {
    std::unique_lock lock(mutex_);
    Require(ready_.wait_for(lock, kWait, [&] { return read_only_ == expected; }),
            "observe read-only through QuorumKit");
  }

  void WaitForData(const std::vector<std::string>& expected) {
    std::unique_lock lock(mutex_);
    Require(ready_.wait_for(lock, kWait, [&] { return data_.size() >= expected.size(); }), "wait for apply");
    Require(data_ == expected, "check applied records");
  }

 private:
  std::mutex mutex_;
  std::condition_variable ready_;
  std::vector<std::string> data_;
  uint64_t term_ = 0;
  bool two_voters_ = false;
  bool read_only_ = false;
};

class StockState : public braft::StateMachine {
 public:
  void on_apply(braft::Iterator& entries) override {
    for (; entries.valid(); entries.next()) {
      applied.Append(entries.data().to_string());
    }
  }

  void on_leader_start(int64_t term) override { applied.Leader(static_cast<uint64_t>(term)); }

  int on_snapshot_load(braft::SnapshotReader* reader) override {
    std::ifstream file(std::filesystem::path(reader->get_path()) / "state", std::ios::binary);
    if (!file) {
      return -1;
    }

    std::string data(std::istreambuf_iterator<char>{file}, {});
    if (file.bad()) {
      return -1;
    }

    applied.Append(std::move(data));
    return 0;
  }

  Applied applied;
};

class StockNode {
 public:
  StockNode(const braft::PeerId& peer, const std::filesystem::path& path, const std::vector<braft::PeerId>& voters,
            StockState& app, int timeout_ms, bool enable_cli = false)
      : StockNode(peer, {.log = path / "log", .raft_meta = path / "raft_meta", .snapshot = path / "snapshot"}, voters,
                  app, timeout_ms, {}, enable_cli) {}

  StockNode(const braft::PeerId& peer, const compat::StorageDirectories& paths,
            const std::vector<braft::PeerId>& voters, StockState& app, int timeout_ms, std::string metadata_uri = {},
            bool enable_cli = false)
      : node_(kGroup, peer) {
    braft::NodeOptions options;
    options.initial_conf = braft::Configuration(voters);
    options.fsm = &app;
    options.log_uri = "local://" + paths.log.string();
    options.raft_meta_uri = metadata_uri.empty() ? "local://" + paths.raft_meta.string() : std::move(metadata_uri);
    options.snapshot_uri = "local://" + paths.snapshot.string();
    options.snapshot_interval_s = 0;
    options.election_timeout_ms = timeout_ms;
    options.disable_cli = !enable_cli;
    Require(node_.init(options) == 0, "open stock braft directory");
  }

  ~StockNode() {
    node_.shutdown(nullptr);
    node_.join();
  }

  void Submit(uint64_t term, const std::string& data) {
    butil::IOBuf payload;
    Require(payload.append(data) == 0, "build braft proposal");
    braft::Task task;
    task.data = &payload;
    task.expected_term = static_cast<int64_t>(term);
    node_.apply(task);
  }

  void SetReadOnly(bool value) {
    if (value) {
      node_.enter_readonly_mode();
    } else {
      node_.leave_readonly_mode();
    }
  }

  void WaitForReadOnly(bool expected) {
    const auto deadline = std::chrono::steady_clock::now() + kWait;
    while (node_.readonly() != expected) {
      Require(std::chrono::steady_clock::now() < deadline, "observe read-only through stock braft");
      std::this_thread::sleep_for(10ms);
    }
  }

  void TransferTo(const braft::PeerId& peer) {
    Require(node_.transfer_leadership_to(peer) == 0, "transfer from stock braft");
  }

 private:
  braft::Node node_;
};

void RunCommand(compat::LiveReplica& replica, std::function<std::error_code(compat::Driver&, compat::TimeMs)> command,
                const char* action) {
  auto done = std::make_shared<std::promise<std::error_code>>();
  auto result = done->get_future();
  Require(replica.Post(
              [done, command = std::move(command)](auto& driver, auto now) { done->set_value(command(driver, now)); }),
          action);
  Require(result.wait_for(kWait) == std::future_status::ready, action);
  Check(result.get(), action);
}

void Submit(compat::LiveReplica& replica, uint64_t term, std::string_view data) {
  RunCommand(
      replica,
      [term, data = std::string(data)](auto& driver, auto now) {
        quorumkit::LogPosition position;
        return driver.Submit(now, term, data, position);
      },
      "submit to QuorumKit");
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

std::optional<std::string> QueryLeader(const std::string& address, std::string_view group,
                                       std::optional<std::string> peer, std::error_code& error,
                                       const brpc::Authenticator* authenticator = nullptr) {
  brpc::Channel channel;
  brpc::ChannelOptions options;
  options.max_retry = 0;
  options.timeout_ms = 2000;
  options.auth = authenticator;
  Require(channel.Init(address.c_str(), &options) == 0, "connect to braft CLI");

  brpc::Controller controller;
  braft::GetLeaderRequest request;
  request.set_group_id(std::string(group));
  if (peer) {
    request.set_peer_id(*peer);
  }

  braft::GetLeaderResponse response;
  braft::CliService_Stub(&channel).get_leader(&controller, &request, &response, nullptr);
  if (controller.Failed()) {
    error = {controller.ErrorCode(), std::system_category()};
    return std::nullopt;
  }

  error.clear();
  return response.leader_id();
}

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

std::string ReserveDualStackAddress() {
  butil::EndPoint listen;
  Require(butil::str2endpoint("[::]:0", &listen) == 0, "parse dual-stack listener");
  const butil::fd_guard socket(butil::tcp_listen(listen));
  Require(socket >= 0 && butil::get_local_side(socket, &listen) == 0, "reserve dual-stack port");
  return butil::endpoint2str(listen).c_str();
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

void LimitServedSnapshotBytes() {
  TempDirectory root;
  constexpr std::string_view payload = "snapshot payload";
  std::error_code ec;
  const compat::SnapshotManifest manifest{.index = 3, .term = 2, .peers = {"127.0.0.1:8001:0"}};
  auto publication = compat::StagedSnapshot::CaptureLocal(
      root.Path(), manifest,
      [&](const auto& directory, auto& entries) {
        std::ofstream file(directory / "state");
        file << payload;
        file.close();
        entries.push_back({.name = "state", .user_meta = {}, .source = {}, .checksum = {}});
        return file ? std::error_code{} : std::make_error_code(std::errc::io_error);
      },
      ec);
  Check(ec, "capture snapshot for rate limit");
  Check(publication->Publish(), "publish snapshot for rate limit");

  std::atomic<std::size_t> limit = 2;
  std::atomic<std::size_t> calls = 0;
  std::atomic<std::size_t> returned = 0;
  auto quota = std::make_shared<const compat::SnapshotRateLimit>(
      compat::SnapshotRateLimit{.reserve =
                                    [&](auto requested) {
                                      ++calls;
                                      return std::min(limit.load(), requested);
                                    },
                                .return_unused = [&](auto reserved, auto used, auto) { returned += reserved - used; }});
  auto endpoint = compat::RpcEndpoint::Listen("127.0.0.1:0", 2, [](auto, const auto&) { return true; }, ec);
  Check(ec, "listen for snapshot reads");
  compat::SnapshotExport offer;
  const auto address = endpoint->Address();
  Check(endpoint->Export({.directory = publication->Directory(), .manifest = manifest}, address, offer, quota),
        "export snapshot with a shared rate limit");
  compat::RemoteSnapshotReader reader;
  Check(compat::ParseSnapshotUri(offer.uri, reader), "decode reader ID");

  brpc::Channel channel;
  brpc::ChannelOptions options;
  options.protocol = "baidu_std";
  options.max_retry = 0;
  options.timeout_ms = 1000;
  Require(channel.Init(address.c_str(), &options) == 0, "connect to the snapshot reader");
  const auto get = [&](const char* filename, int64_t offset, bool partial) {
    braft::GetFileRequest request;
    request.set_reader_id(reader.reader_id);
    request.set_filename(filename);
    request.set_offset(offset);
    request.set_count(4);
    request.set_read_partly(partial);
    using Result = std::pair<std::error_code, compat::RpcPacket>;
    auto promise = std::make_shared<std::promise<Result>>();
    auto done = promise->get_future();
    compat::SendRpc(channel, compat::RpcMethod::kGetFile, {.body = request.SerializeAsString(), .attachment = {}},
                    [promise](auto error, auto packet) { promise->set_value({error, std::move(packet)}); });
    Require(done.wait_for(kWait) == std::future_status::ready, "wait for the file reply");
    return done.get();
  };

  Require(get("state", 0, false).first == std::errc::resource_unavailable_try_again && calls == 1 && returned == 2,
          "return the unused budget on an indivisible read");
  const auto [read_error, packet] = get("state", 1, true);
  Check(read_error, "read with a partial budget");
  braft::GetFileResponse response;
  Require(response.ParseFromString(packet.body) && response.read_size() == 2 && !response.eof(),
          "report the partial chunk size");
  std::vector<compat::FilePiece> pieces;
  Check(compat::DecodeFilePieces(packet.attachment, 1, 2, pieces), "decode the partial chunk");
  Require(pieces.size() == 1 && pieces[0].offset == 1 && pieces[0].data == payload.substr(1, 2),
          "read the requested offset");
  Require(calls == 2 && returned == 2, "charge the bytes read");

  limit = 0;
  Require(get("state", 3, true).first == std::errc::resource_unavailable_try_again, "deny a read with no budget");
  Check(get("__raft_snapshot_meta", 0, true).first, "serve the manifest without reserving bytes");
  Require(calls == 3 && returned == 2, "limit only file payloads");
}

void ServeExternalSnapshot() {
  std::atomic<bool> allow = false;
  std::atomic<unsigned> opens = 0;
  std::error_code ec;
  auto runtime = compat::LiveRuntime::Start(
      {.listen = "127.0.0.1:0",
       .authorize = [&](auto method, const auto&) { return allow && method == compat::RpcMethod::kGetFile; }},
      ec);
  Check(ec, "listen for caller-owned snapshot reads");

  const compat::SnapshotManifest manifest{.index = 4,
                                          .term = 2,
                                          .peers = {"127.0.0.1:8001:0"},
                                          .old_peers = {},
                                          .files = {{.name = "state", .user_meta = {}, .source = {}, .checksum = {}}}};
  auto data = std::make_shared<const std::string>("state");
  std::weak_ptr<const std::string> pinned = data;
  compat::SnapshotExport offer;
  const auto address = runtime->Address();
  Check(runtime->ExportSnapshot(
            manifest,
            [data, &opens](auto name, auto& file) {
              if (name != "state") {
                return std::make_error_code(std::errc::no_such_file_or_directory);
              }

              ++opens;
              file = {.size = data->size(), .read = [data](auto offset, auto out) {
                        std::ranges::copy(std::string_view(*data).substr(offset, out.size()), out.begin());
                        return std::error_code{};
                      }};
              return std::error_code{};
            },
            address, offer),
        "export caller-owned snapshot files");
  data.reset();
  Require(!pinned.expired(), "keep the caller's image while advertised");
  compat::RemoteSnapshotReader source;
  Check(compat::ParseSnapshotUri(offer.uri, source), "parse caller-owned reader URI");

  brpc::ChannelOptions options;
  options.protocol = "baidu_std";
  options.max_retry = 0;
  options.timeout_ms = 1000;
  brpc::Channel channel;
  Require(channel.Init(address.c_str(), &options) == 0, "connect to the caller-owned reader");
  const auto get = [&](const char* filename, compat::RpcPacket& response) {
    braft::GetFileRequest request;
    request.set_reader_id(source.reader_id);
    request.set_filename(filename);
    request.set_offset(0);
    request.set_count(8);
    return compat::detail::CallRpc(channel, compat::RpcMethod::kGetFile,
                                   {.body = request.SerializeAsString(), .attachment = {}}, response);
  };

  compat::RpcPacket response;
  Require(get("state", response) == std::errc::permission_denied && opens == 0,
          "check access policy before opening a file");
  allow = true;
  Check(get("state", response), "read a caller-owned file");
  braft::GetFileResponse decoded;
  Require(decoded.ParseFromString(response.body) && decoded.read_size() == 5 && decoded.eof() && opens == 1,
          "report the caller-owned read size");
  std::vector<compat::FilePiece> pieces;
  Check(compat::DecodeFilePieces(response.attachment, 0, 5, pieces), "decode caller-owned contents");
  Require(pieces.size() == 1 && pieces[0].data == "state", "preserve caller-owned bytes");

  offer.reader.reset();
  Require(get("state", response) == std::errc::no_such_file_or_directory && opens == 1,
          "stop new reads after closing the offer");
  runtime.reset();
  Require(pinned.expired(), "release the caller's image");
}

enum class SnapshotDownload {
  kRetry,
  kExpire,
  kStop,
  kLocalLimit,
  kStopWaiting,
  kFailWaiting,
  kIPv4Egress,
  kIPv6Egress
};

void DownloadSnapshot(SnapshotDownload scenario) {
  TempDirectory root;
  const auto source = root.Path() / "source";
  const auto destination = root.Path() / "replica";
  std::filesystem::create_directory(source);

  struct PendingFile {
    compat::RpcPacket packet;
    compat::RpcReply reply;
  };

  std::promise<PendingFile> pending;
  auto requested = pending.get_future();
  std::unique_ptr<compat::SnapshotFiles> reader;
  std::atomic<const compat::SnapshotFiles*> active_reader = nullptr;
  std::atomic<int> chunk_attempts = 0;
  std::atomic<int> reservations = 0;
  const bool local_limit = scenario == SnapshotDownload::kLocalLimit;
  const bool ipv4_egress = scenario == SnapshotDownload::kIPv4Egress;
  const bool restrict_egress = ipv4_egress || scenario == SnapshotDownload::kIPv6Egress;
  std::atomic<int> file_calls = 0;
  auto files = compat::MakeFileRpcService([&](auto, auto packet, auto reply) {
    ++file_calls;
    braft::GetFileRequest request;
    if (!request.ParseFromString(packet.body)) {
      reply(std::make_error_code(std::errc::invalid_argument), {});
      return;
    }

    if (request.filename() == "state" && !restrict_egress) {
      if (local_limit) {
        ++chunk_attempts;
        if (request.count() != 2) {
          reply(std::make_error_code(std::errc::invalid_argument), {});
          return;
        }
      } else if (request.offset() == 4) {
        const auto attempt = ++chunk_attempts;
        if (scenario == SnapshotDownload::kExpire || (scenario == SnapshotDownload::kRetry && attempt == 1)) {
          reply(std::make_error_code(std::errc::resource_unavailable_try_again), {});
        } else {
          pending.set_value({std::move(packet), std::move(reply)});
        }
        return;
      }
    }

    compat::RpcPacket response;
    const auto* open = active_reader.load();
    const auto ec = open ? open->GetFile(packet, response) : std::make_error_code(std::errc::no_such_file_or_directory);
    reply(ec, std::move(response));
  });

  brpc::Server server;
  Require(server.AddService(files.get(), brpc::SERVER_DOESNT_OWN_SERVICE) == 0, "attach the snapshot source");
  brpc::ServerOptions server_options;
  server_options.has_builtin_services = false;
  if (restrict_egress) {
    for (int attempt = 0; attempt < 8 && !server.IsRunning(); ++attempt) {
      const auto listen = ReserveDualStackAddress();
      (void)server.Start(listen.c_str(), &server_options);
    }
  } else {
    (void)server.Start("127.0.0.1:0", &server_options);
  }

  Require(server.IsRunning(), "start the snapshot source");
  const std::string listen = butil::endpoint2str(server.listen_address()).c_str();
  const auto port = listen.substr(listen.find_last_of(':'));
  const auto address = "127.0.0.1" + port;
  const auto ipv6 = "[::1]" + port;
  const auto sender = restrict_egress ? "192.0.2.4:8100:7" : address + ":7";
  const compat::SnapshotManifest manifest{.index = 3, .term = 2, .peers = {sender}};
  std::error_code error;
  auto publication = compat::StagedSnapshot::CaptureLocal(
      source, manifest,
      [](const auto& directory, auto& entries) {
        std::ofstream file(directory / "state");
        file << "snapshot payload";
        file.close();
        entries.push_back({.name = "state", .user_meta = {}, .source = {}, .checksum = {}});
        return file ? std::error_code{} : std::make_error_code(std::errc::io_error);
      },
      error);
  Check(error, "capture source snapshot");
  Check(publication->Publish(), "publish source snapshot");
  reader = compat::SnapshotFiles::Open(publication->Directory(), {.reader_id = 1}, error);
  Check(error, "open the snapshot reader");
  active_reader.store(reader.get());

  compat::LiveRuntime::Options runtime_options{.listen = "127.0.0.1:0",
                                               .authorize = [](auto, const auto&) { return true; }};
  if (restrict_egress) {
    using Family = compat::LiveRuntime::OutboundFamily;
    runtime_options.outbound_family = ipv4_egress ? Family::kIPv4 : Family::kIPv6;
    runtime_options.resolve_peer = [&](auto group, auto peer) {
      return group == kGroup && peer == sender ? std::vector<std::string>{address, ipv6} : std::vector<std::string>{};
    };
  }

  auto runtime = compat::LiveRuntime::Start(std::move(runtime_options), error);
  Check(error, "start the receiver runtime");
  const auto receiver = runtime->Address() + ":7";
  const bool expire = scenario == SnapshotDownload::kExpire;
  const bool fail_waiting = scenario == SnapshotDownload::kFailWaiting;
  const bool stall = fail_waiting || scenario == SnapshotDownload::kStopWaiting;
  const auto failure = std::make_error_code(std::errc::io_error);
  std::promise<void> waiting;
  auto throttled = waiting.get_future();
  std::shared_ptr<const compat::SnapshotRateLimit> budget;
  if (local_limit) {
    budget = std::make_shared<const compat::SnapshotRateLimit>(
        compat::SnapshotRateLimit{.reserve = [&](auto) -> std::size_t { return ++reservations == 1 ? 0 : 2; }});
  } else if (stall) {
    budget = std::make_shared<const compat::SnapshotRateLimit>(
        compat::SnapshotRateLimit{.reserve = [](auto) { return 0; },
                                  .retry_delay =
                                      [&] {
                                        waiting.set_value();
                                        return std::chrono::milliseconds(60000);
                                      }});
  }

  const compat::LiveReplica::Options options{.replica = {.data_directory = destination,
                                                         .group_id = kGroup,
                                                         .local_peer = receiver,
                                                         .snapshot_voters = {.peers = {sender}, .old_peers = {}}},
                                             .download = {.chunk_bytes = 4, .rate_limit = budget},
                                             .rpc_timeout_ms = expire ? 500 : 10000,
                                             .install_timeout_ms = expire ? 500 : 120000};
  std::atomic<int> restored = 0;
  const compat::LiveReplica::Callbacks callbacks{
      .apply = [&](auto, const auto&) { return fail_waiting ? failure : std::error_code{}; },
      .load =
          [&](const auto& directory, const auto&) {
            std::ifstream file(directory / "state");
            const std::string bytes{std::istreambuf_iterator<char>(file), {}};
            if (bytes != "snapshot payload") {
              return std::make_error_code(std::errc::illegal_byte_sequence);
            }

            ++restored;
            return std::error_code{};
          },
      .capture = {},
      .view = {},
      .failed = {}};
  auto replica = compat::LiveReplica::Open(runtime, options, callbacks, error);
  Check(error, "open the snapshot receiver");

  brpc::ChannelOptions client_options;
  client_options.protocol = "baidu_std";
  client_options.max_retry = 0;
  client_options.timeout_ms = 10000;
  brpc::Channel channel;
  Require(channel.Init(runtime->Address().c_str(), &client_options) == 0, "connect to the snapshot receiver");
  const auto send_install = [&](const std::string& source_address) {
    compat::RpcPacket install;
    Check(compat::EncodeInstallSnapshot({.group_id = kGroup,
                                         .server_id = sender,
                                         .peer_id = receiver,
                                         .term = 2,
                                         .snapshot = manifest,
                                         .uri = "remote://" + source_address + "/1"},
                                        install),
          "encode snapshot offer");
    using InstallReply = std::pair<std::error_code, compat::RpcPacket>;
    auto reply = std::make_shared<std::promise<InstallReply>>();
    auto installed = reply->get_future();
    compat::SendRpc(channel, compat::RpcMethod::kInstallSnapshot, std::move(install),
                    [reply](auto ec, auto packet) { reply->set_value({ec, std::move(packet)}); });
    return installed;
  };
  auto installed = send_install(restrict_egress ? "192.0.2.5:8100" : address);
  const auto wait_for_install = [&] {
    Require(installed.wait_for(kWait) == std::future_status::ready, "wait for the snapshot install reply");
    return installed.get();
  };

  const auto storage = destination / "snapshot";
  if (restrict_egress) {
    Require(wait_for_install().first == std::errc::invalid_argument && file_calls == 0,
            "deny a reader outside the sender's routes");
    installed = send_install(ipv4_egress ? ipv6 : address);
    const auto [error, packet] = wait_for_install();
    Check(error, "reply to an offer outside the outbound family");
    braft::InstallSnapshotResponse response;
    Require(response.ParseFromString(packet.body) && !response.success() && file_calls == 0,
            "make no file requests outside the outbound family");

    installed = send_install(ipv4_egress ? address : "[0:0:0:0:0:0:0:1]" + port);
    const auto [allowed_error, allowed_packet] = wait_for_install();
    Check(allowed_error, "install from an address in the sender's routes");
    Require(response.ParseFromString(allowed_packet.body) && response.success() && restored == 1 && file_calls > 0,
            "fetch files from the allowed address of the same peer");
    return;
  }

  if (local_limit) {
    const auto [ec, packet] = wait_for_install();
    Check(ec, "finish the locally throttled install");
    braft::InstallSnapshotResponse response;
    Require(response.ParseFromString(packet.body) && response.success() && restored == 1,
            "restore a snapshot read with a local byte budget");
    Require(chunk_attempts == 8 && reservations == chunk_attempts + 1, "wait for local bytes before sending a request");
    return;
  }

  if (expire) {
    const auto [ec, packet] = wait_for_install();
    Check(ec, "finish the stalled snapshot install");
    braft::InstallSnapshotResponse response;
    Require(response.ParseFromString(packet.body) && !response.success(), "refuse an incomplete snapshot");
    Require(chunk_attempts > 0 && restored == 0 && std::filesystem::is_empty(storage),
            "drop the staged snapshot when the retry window ends");
    return;
  }

  std::optional<PendingFile> request;
  if (stall) {
    Require(throttled.wait_for(kWait) == std::future_status::ready, "wait for the snapshot retry delay");
  } else {
    Require(requested.wait_for(kWait) == std::future_status::ready, "wait for the snapshot payload request");
    request = requested.get();
  }

  const bool staged = !std::filesystem::is_empty(storage);
  const auto release_file_reply = [&] {
    compat::RpcPacket response;
    const auto file_error = reader->GetFile(request->packet, response);
    request->reply(file_error, std::move(response));
  };

  if (scenario == SnapshotDownload::kRetry) {
    release_file_reply();
    Require(staged, "keep the staged snapshot while fetching payload");
    Require(chunk_attempts == 2, "retry the throttled payload offset");
    const auto [ec, packet] = wait_for_install();
    Check(ec, "finish the snapshot install");
    braft::InstallSnapshotResponse installed_snapshot;
    Require(installed_snapshot.ParseFromString(packet.body) && installed_snapshot.success() && restored == 1,
            "restore the snapshot after the retry");
    return;
  }

  if (fail_waiting) {
    Require(staged, "keep the staged snapshot while waiting for payload");
    braft::AppendEntriesRequest append;
    append.set_group_id(kGroup);
    append.set_server_id(sender);
    append.set_peer_id(receiver);
    append.set_term(2);
    append.set_prev_log_term(0);
    append.set_prev_log_index(0);
    append.set_committed_index(1);
    auto* entry = append.add_entries();
    entry->set_term(2);
    entry->set_type(braft::ENTRY_TYPE_DATA);
    entry->set_data_len(1);

    auto done = std::make_shared<std::promise<std::error_code>>();
    auto applied = done->get_future();
    compat::SendRpc(channel, compat::RpcMethod::kAppendEntries, {.body = append.SerializeAsString(), .attachment = "x"},
                    [done](auto ec, auto) { done->set_value(ec); });
    Require(applied.wait_for(kWait) == std::future_status::ready && applied.get() == std::errc::io_error,
            "report the failed apply");
    Require(wait_for_install().first == std::errc::io_error, "fail the stalled install with the replica error");
    Require(restored == 0 && std::filesystem::is_empty(storage), "discard the snapshot on replica failure");
    return;
  }

  auto duplicate_options = options;
  duplicate_options.replica.group_id = "duplicate";
  auto duplicate = compat::LiveReplica::Open(runtime, std::move(duplicate_options), callbacks, error);
  const bool locked = !duplicate && error == std::errc::resource_unavailable_try_again;

  auto finished = std::make_shared<std::promise<void>>();
  auto stopped = finished->get_future();
  compat::LiveReplica* self = replica.get();
  replica->RequestStop([self, finished] { self->RequestStop([finished] { finished->set_value(); }); });
  const auto stop_status = stopped.wait_for(kWait);
  if (request) {
    // The server still owns its reply after the client cancels the call.
    // Finish it before any check can unwind into the server's destructor.
    release_file_reply();
  }

  Require(staged, "keep the staged snapshot while fetching payload");
  Require(locked, "keep the receiver directory locked during download");
  Require(stop_status == std::future_status::ready, "stop without waiting for the snapshot source");
  Require(wait_for_install().first == std::errc::operation_canceled, "cancel the pending install reply on stop");
  replica->Join();
  replica.reset();
  Require(restored == 0 && std::filesystem::is_empty(storage), "discard the interrupted snapshot");

  replica = compat::LiveReplica::Open(runtime, options, callbacks, error);
  Check(error, "reopen the snapshot receiver after stop");
  RunCommand(
      *replica,
      [](auto& driver, auto) {
        compat::ReplicaView view;
        if (auto ec = driver.GetView(view)) {
          return ec;
        }

        return view.snapshot.index == 0 && view.status.hard_state.term == 2
                   ? std::error_code{}
                   : std::make_error_code(std::errc::state_not_recoverable);
      },
      "recover the durable term without installing the snapshot");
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
                                            .driver = {.election_timeout_ms = 30000},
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

    std::error_code Find(std::optional<quorumkit::SnapshotMetadata>& latest) override {
      latest.reset();
      return {};
    }

    quorumkit::SnapshotPublication Capture(const quorumkit::SnapshotMetadata& expected) override {
      index_ = expected.position.index;
      return {.error = {}, .published = true};
    }

    std::error_code Load(const quorumkit::SnapshotMetadata&) override { return Unexpected(); }
    std::error_code Publish(const compat::StagedSnapshot&) override { return Unexpected(); }
    std::error_code Export(const quorumkit::SnapshotMetadata&, compat::SnapshotExport&) override {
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

void MixedPeers() {
  TempDirectory root;
  const auto stock_path = root.Path() / "stock";
  std::filesystem::create_directory(stock_path);
  StockServer server;
  const auto braft_peer = server.Peer();

  std::atomic<bool> allow_peer = true;
  std::atomic<bool> allow_snapshot = false;
  std::atomic<bool> allow_transfer = false;
  std::atomic<bool> allow_membership = false;
  std::error_code error;
  auto runtime = compat::LiveRuntime::Start(
      {.listen = "127.0.0.1:0",
       .authorize = [](auto, const auto& address) { return address.remote_ip == "127.0.0.1"; },
       .authorize_cli =
           [&allow_peer, &allow_snapshot, &allow_transfer, &allow_membership](auto method, const auto& address) {
             const bool membership = method == compat::RpcMethod::kAddPeer ||
                                     method == compat::RpcMethod::kRemovePeer ||
                                     method == compat::RpcMethod::kChangePeers;
             const bool allowed = method == compat::RpcMethod::kGetLeader ||
                                  (method == compat::RpcMethod::kCaptureSnapshot && allow_snapshot.load()) ||
                                  (method == compat::RpcMethod::kTransferLeader && allow_transfer.load()) ||
                                  (membership && allow_membership.load());
             return allowed && address.remote_ip == "127.0.0.1" && address.group == kGroup &&
                    (address.recipient.empty() || allow_peer.load());
           }},
      error);
  Check(error, "listen on QuorumKit port");
  const auto local = braft::PeerId(runtime->Address() + ":7").to_string();

  const std::string first("quorumkit\0write", 15);
  std::atomic<bool> fail_capture = false;
  std::atomic<unsigned> captures = 0;
  const auto capture = [&](const auto& directory, auto& files) {
    ++captures;
    if (fail_capture) {
      return std::make_error_code(std::errc::io_error);
    }

    std::ofstream file(directory / "state", std::ios::binary);
    file.write(first.data(), first.size());
    file.close();
    files.push_back({.name = "state", .user_meta = {}, .source = {}, .checksum = {}});
    return file ? std::error_code{} : std::make_error_code(std::errc::io_error);
  };

  StockState stock_state;
  Applied applied;
  auto replica =
      compat::LiveReplica::Open(runtime,
                                {.replica = {.data_directory = root.Path() / "quorumkit",
                                             .group_id = kGroup,
                                             .local_peer = local,
                                             .snapshot_voters = {.peers = {local}, .old_peers = {}}},
                                 .driver = {.election_timeout_ms = 1000, .election_jitter_ms = 0, .heartbeat_ms = 60},
                                 .prune_snapshots = true},
                                {.apply =
                                     [&](auto, const auto& entry) {
                                       if (entry.type == compat::EntryType::kData) {
                                         applied.Append(entry.payload);
                                       }

                                       return std::error_code{};
                                     },
                                 .load = {},
                                 .capture = capture,
                                 .view = [&](const auto& view) { applied.Observe(view); },
                                 .failed = {}},
                                error);
  Check(error, "open mixed QuorumKit replica");
  const auto first_term = applied.WaitForLeader();
  Require(QueryLeader(runtime->Address(), kGroup, local, error) == local && !error, "query the local leader");
  Require(QueryLeader(runtime->Address(), kGroup, {}, error) == local && !error, "query the group leader");
  Require(!QueryLeader(runtime->Address(), kGroup, std::string{}, error) && error == std::errc::invalid_argument,
          "reject an empty peer ID");
  Require(!QueryLeader(runtime->Address(), "other", local, error) && error == std::errc::permission_denied,
          "deny CLI for another group");
  allow_peer = false;
  Require(!QueryLeader(runtime->Address(), kGroup, local, error) && error == std::errc::permission_denied,
          "deny CLI for this peer");
  Require(!QueryLeader(runtime->Address(), kGroup, {}, error) && error == std::errc::permission_denied,
          "deny discovery through a group query when peer access is denied");
  allow_peer = true;

  Submit(*replica, first_term, first);
  applied.WaitForData({first});

  braft::cli::CliOptions cli;
  cli.timeout_ms = 3000;
  cli.max_retry = 0;
  const auto save = [&] { return braft::cli::snapshot(kGroup, braft::PeerId(local), cli); };
  Require(save().error_code() == EACCES, "deny snapshot requests by method");
  Require(captures == 0, "do not capture on denial");
  allow_snapshot = true;
  fail_capture = true;
  Require(save().error_code() == EIO, "report capture errors");
  fail_capture = false;
  Require(save().ok(), "publish QuorumKit snapshot through braft CLI");
  Require(save().ok() && captures == 2, "skip capture at the current snapshot index");

  const auto snapshot_storage = root.Path() / "quorumkit" / "snapshot";
  std::optional<compat::PublishedSnapshot> original;
  Check(compat::LoadLatestSnapshot(snapshot_storage, original), "find the first snapshot");
  Require(original.has_value(), "published first snapshot");

  StockNode stock(braft_peer, stock_path, {braft_peer, braft::PeerId(local)}, stock_state, 1200);
  const braft::Configuration cli_peers(std::vector{braft::PeerId(local)});
  const auto add = [&] { return braft::cli::add_peer(kGroup, cli_peers, braft_peer, cli); };
  Require(add().error_code() == EACCES, "deny membership requests by method");
  allow_membership = true;
  Require(braft::cli::remove_peer(kGroup, cli_peers, braft::PeerId(local), cli).error_code() == EINVAL,
          "do not remove the last voter");
  Require(add().ok(), "commit a stock braft voter through the CLI");
  stock_state.applied.WaitForData({first});
  applied.WaitForTwoVoters();

  stock.SetReadOnly(true);
  applied.WaitForReadOnly(true);
  RunCommand(
      *replica,
      [first_term](auto& driver, auto now) {
        quorumkit::LogPosition position;
        const auto error = driver.Submit(now, first_term, "read-only", position);
        return error == std::errc::read_only_file_system ? std::error_code{}
                                                         : std::make_error_code(std::errc::state_not_recoverable);
      },
      "reject a write when the stock voter is read-only");
  stock.SetReadOnly(false);
  applied.WaitForReadOnly(false);

  brpc::Channel channel;
  brpc::ChannelOptions options;
  options.timeout_ms = cli.timeout_ms;
  options.max_retry = 0;
  Require(channel.Init(runtime->Address().c_str(), &options) == 0, "connect to the leader CLI");

  brpc::Controller controller;
  braft::RemovePeerRequest remove;
  remove.set_group_id(kGroup);
  remove.set_leader_id(local);
  remove.set_peer_id(braft_peer.to_string());
  braft::RemovePeerResponse removed;
  braft::CliService_Stub(&channel).remove_peer(&controller, &remove, &removed, nullptr);
  Require(!controller.Failed(), "remove the stock voter");
  Require(removed.old_peers_size() == 2 && removed.old_peers(0) == local &&
              removed.old_peers(1) == braft_peer.to_string() && removed.new_peers_size() == 1 &&
              removed.new_peers(0) == local,
          "report old and new voters");

  const braft::Configuration both(std::vector{braft::PeerId(local), braft_peer});
  Require(braft::cli::change_peers(kGroup, cli_peers, both, cli).ok(), "replace the voter list through the CLI");
  applied.WaitForTwoVoters();
  Require(save().ok() && captures == 3, "publish a snapshot with the new voters");

  const auto transfer = [&](const auto& peer) { return braft::cli::transfer_leader(kGroup, cli_peers, peer, cli); };
  Require(transfer(braft_peer).error_code() == EACCES, "deny transfer requests by method");
  allow_transfer = true;
  Require(!transfer(braft::PeerId("127.0.0.1:9:9")).ok(), "reject transfer to a nonvoter");
  Require(transfer(braft_peer).ok(), "transfer to stock braft through the CLI");
  const auto stock_term = stock_state.applied.WaitForLeader();
  Require(stock_term > first_term, "check transferred term");

  const auto set_read_only = [&](bool value) {
    RunCommand(*replica, [value](auto& driver, auto) { return driver.SetReadOnly(value); }, "set replica read-only");
  };
  set_read_only(true);
  stock.WaitForReadOnly(true);
  set_read_only(false);
  stock.WaitForReadOnly(false);

  const std::string second("stock\0write", 11);
  stock.Submit(stock_term, second);
  stock_state.applied.WaitForData({first, second});
  applied.WaitForData({first, second});
  RunCommand(*replica, [](auto&, auto) { return std::error_code{}; }, "wait for the follower view");
  Require(QueryLeader(runtime->Address(), kGroup, local, error) == braft_peer.to_string() && !error,
          "query the leader from a follower after transfer");
  replica->RequestStop();
  replica->Join();
  Require(!QueryLeader(runtime->Address(), kGroup, local, error) && error == std::errc::no_such_file_or_directory,
          "remove the CLI route on stop");

  std::optional<compat::PublishedSnapshot> latest;
  Check(compat::LoadLatestSnapshot(snapshot_storage, latest), "find the snapshot with the new voters");
  Require(latest && latest->manifest.index > original->manifest.index, "keep the latest snapshot");
  Require(!std::filesystem::exists(original->directory), "prune the superseded snapshot");
}

void OverlapAppendsToStock() {
  TempDirectory root;
  StockServer server;
  const auto stock_peer = server.Peer();
  const braft::PeerId local_peer("127.0.0.1:1:7");
  const auto stock_dir = root.Path() / "stock";
  std::filesystem::create_directory(stock_dir);
  StockState stock_state;
  StockNode stock(stock_peer, stock_dir, {local_peer, stock_peer}, stock_state, 5000);

  const auto shim_dir = root.Path() / "quorumkit";
  for (const auto* directory : {"raft_meta", "log", "snapshot"}) {
    std::filesystem::create_directories(shim_dir / directory);
  }

  std::error_code error;
  std::vector<std::string> applied;
  auto driver = compat::Driver::Open(
      {.data_directory = shim_dir,
       .group_id = kGroup,
       .local_peer = local_peer.to_string(),
       .snapshot_voters = {.peers = {local_peer.to_string(), stock_peer.to_string()}, .old_peers = {}}},
      {.election_timeout_ms = 100,
       .election_jitter_ms = 0,
       .heartbeat_ms = 10,
       .max_append_flights = 3,
       .max_pending_append_entries = 2},
      0,
      [&](auto, const auto& entry) {
        if (entry.type == compat::EntryType::kData) {
          applied.push_back(entry.payload);
        }

        return std::error_code{};
      },
      error);
  Check(error, "open pipelined leader");

  brpc::Channel channel;
  brpc::ChannelOptions options;
  options.timeout_ms = 2000;
  options.max_retry = 0;
  Require(channel.Init(stock_peer.addr, &options) == 0, "dial stock follower");
  const auto send = [&](const auto& request) {
    Require(request.token.peer == stock_peer.to_string(), "send to the stock voter");
    compat::RpcPacket reply;
    Check(compat::detail::CallRpc(channel, request.token.method, request.packet, reply), "send to stock braft");
    return reply;
  };
  const auto pump = [&](auto now) {
    for (int round = 0; round < 12; ++round) {
      const auto requests = driver->TakeRequests();
      if (requests.empty()) {
        return;
      }

      for (const auto& request : requests) {
        Check(driver->Complete(now, request.token, send(request)), "complete stock reply");
      }
    }

    Require(false, "drain the stock requests");
  };

  Check(driver->Tick(100), "campaign against stock braft");
  pump(100);
  compat::ReplicaView view;
  Check(driver->GetView(view), "read leader state");
  Require(view.leader_ready, "commit the leader barrier with stock braft");

  const std::vector<std::string> payloads{"one", "two", "three"};
  quorumkit::LogPosition last;
  for (const auto& data : payloads) {
    Check(driver->Submit(100, view.status.hard_state.term, data, last), "queue pipelined entry");
  }

  const auto check_append = [](const auto& request, uint64_t prev, const std::string& data) {
    braft::AppendEntriesRequest append;
    Require(request.token.method == compat::RpcMethod::kAppendEntries && append.ParseFromString(request.packet.body) &&
                append.entries_size() == 1 && std::cmp_equal(append.prev_log_index(), prev) &&
                request.packet.attachment == data,
            "check the data flight range and payload");
  };

  const auto first = driver->TakeRequests();
  Require(first.size() == 2, "two data flights fill the entry budget");
  check_append(first[0], last.index - 3, payloads[0]);
  check_append(first[1], last.index - 2, payloads[1]);
  const auto first_reply = send(first[0]);
  const auto second_reply = send(first[1]);
  Require(applied.empty(), "do not apply until the leader receives a match");
  Check(driver->Complete(100, first[1].token, second_reply), "process the later stock reply first");
  Require(applied == std::vector<std::string>{"one", "two"}, "apply through the later reply");

  Check(driver->Tick(110), "schedule the next append");
  const auto rest = driver->TakeRequests();
  Require(rest.size() == 1, "use the free entry slot for the next append");
  check_append(rest.front(), last.index - 1, payloads[2]);
  Check(driver->Complete(110, rest.front().token, send(rest.front())), "complete the third append");
  Check(driver->Complete(110, first[0].token, first_reply), "process the delayed stock reply");
  Require(applied == payloads && driver->AppliedIndex() == last.index, "do not apply the old reply again");

  Check(driver->Tick(120), "advertise the final commit index");
  pump(120);
  stock_state.applied.WaitForData(payloads);
}

void DiskHandoff() {
  TempDirectory root;
  const compat::StorageDirectories paths{
      .log = root.Path() / "entries", .raft_meta = root.Path() / "votes", .snapshot = root.Path() / "images"};
  StockServer server;
  const auto peer = server.Peer();
  uint64_t original_term;
  {
    StockState app;
    StockNode stock(peer, paths, {peer}, app, 120);
    original_term = app.applied.WaitForLeader();
    stock.Submit(original_term, "stock write");
    app.applied.WaitForData({"stock write"});
  }

  uint64_t migrated_term;
  {
    std::error_code error;
    std::vector<std::string> data;
    auto driver = compat::Driver::Open(
        {.data_directory = root.Path() / "unused",
         .group_id = kGroup,
         .local_peer = peer.to_string(),
         .snapshot_voters = {},
         .storage_directories = paths},
        {.election_timeout_ms = 100, .election_jitter_ms = 0, .heartbeat_ms = 10}, 0,
        [&](auto, const auto& entry) {
          if (entry.type == compat::EntryType::kData) {
            data.push_back(entry.payload);
          }

          return std::error_code{};
        },
        error);
    Check(error, "open stock braft log with QuorumKit");
    Check(driver->Tick(100), "elect QuorumKit");
    compat::ReplicaView view;
    Check(driver->GetView(view), "inspect migrated replica");
    migrated_term = view.status.hard_state.term;
    Require(view.leader_ready && migrated_term > original_term, "check migrated term");
    Require(data == std::vector<std::string>{"stock write"}, "replay stock braft proposal");

    Check(driver->SaveSnapshot(100,
                               [&](const auto& directory, auto& files) {
                                 std::ofstream file(directory / "state");
                                 file << data.front();
                                 file.close();
                                 files.push_back({.name = "state", .user_meta = {}, .source = {}, .checksum = {}});
                                 return file ? std::error_code{} : std::make_error_code(std::errc::io_error);
                               }),
          "capture a snapshot in the configured directory");

    quorumkit::LogPosition position;
    Check(driver->Submit(100, migrated_term, "quorumkit write", position), "write QuorumKit proposal");
    Require(driver->AppliedIndex() == position.index, "apply QuorumKit proposal");
  }

  StockState recovered;
  Require(!std::filesystem::exists(root.Path() / "unused"), "leave the default layout untouched");
  StockNode stock(peer, paths, {}, recovered, 120);
  Require(recovered.applied.WaitForLeader() > migrated_term, "check rollback term");
  recovered.applied.WaitForData({"stock write", "quorumkit write"});
}

void StockCliClient(const char* fixture) {
  class EmptyState final : public StockState {
   public:
    void on_snapshot_save(braft::SnapshotWriter*, braft::Closure* done) override {
      captured = true;
      done->Run();
    }

    std::atomic<bool> captured = false;
  };

  TempDirectory primary_directory;
  TempDirectory secondary_directory;
  StockServer primary;
  StockServer secondary;
  EmptyState primary_app;
  StockState secondary_app;
  const auto a = primary.Peer();
  const auto b = secondary.Peer();
  StockNode first(a, primary_directory.Path(), {a}, primary_app, 250, true);
  StockNode second(b, secondary_directory.Path(), {}, secondary_app, 250, true);
  const auto term = primary_app.applied.WaitForLeader();

  RunChild(fixture, {"add", kGroup, a.to_string(), b.to_string()});
  RunChild(fixture, {"snapshot", kGroup, a.to_string(), a.to_string()});
  Require(primary_app.captured, "capture stock braft snapshot through the shim client");
  RunChild(fixture, {"transfer", kGroup, a.to_string(), b.to_string()});
  const auto next_term = secondary_app.applied.WaitForLeader(term);

  RunChild(fixture, {"remove", kGroup, b.to_string(), a.to_string()});
  RunChild(fixture, {"change", kGroup, b.to_string(), a.to_string(), b.to_string()});
  second.Submit(next_term, "after CLI commands");
  primary_app.applied.WaitForData({"after CLI commands"});
  secondary_app.applied.WaitForData({"after CLI commands"});
}

void StockCliReset(const char* fixture) {
  TempDirectory directory;
  StockServer server;
  StockServer offline;
  StockState app;
  const auto local = server.Peer();
  StockNode node(local, directory.Path(), {local, offline.Peer()}, app, 250, true);

  RunChild(fixture, {"reset", kGroup, local.to_string(), local.to_string()});
  const auto term = app.applied.WaitForLeader();
  node.Submit(term, "after forced reset");
  app.applied.WaitForData({"after forced reset"});
}

void CopySnapshotFixture(const char* path, const char* uri) {
  braft::LocalSnapshotStorage destination(path);
  Require(destination.init() == 0, "open stock snapshot destination");
  auto* reader = destination.copy_from(uri);
  Require(reader && destination.close(reader) == 0, "copy served snapshot with stock braft");
}

void CopyStockSnapshot(const char* fixture, const char* stock = nullptr) {
  TempDirectory root;
  StockServer server;
  braft::LocalSnapshotStorage source((root.Path() / "source").string());
  source.set_server_addr(server.Peer().addr);
  Require(source.init() == 0, "open stock snapshot source");
  auto* writer = source.create();
  Require(writer != nullptr, "create stock snapshot writer");
  const auto directory = std::filesystem::path(writer->get_path());
  std::filesystem::create_directory(directory / "nested");
  const std::string payload(256 * 1024 + 37, 'x');
  std::ofstream(directory / "nested/state", std::ios::binary) << payload;

  braft::SnapshotMeta meta;
  meta.set_last_included_index(12);
  meta.set_last_included_term(4);
  meta.add_peers(server.Peer().to_string());
  meta.add_old_peers("127.0.0.1:8501:7");
  braft::LocalFileMeta file;
  file.set_source(braft::FILE_SOURCE_LOCAL);
  file.set_user_meta("stock payload");
  file.set_checksum("payload checksum");
  Require(writer->save_meta(meta) == 0 && writer->add_file("nested/state", &file) == 0,
          "write stock snapshot metadata");
  Require(source.close(writer) == 0, "publish stock snapshot");
  auto* offered = source.open();
  Require(offered != nullptr, "open stock snapshot reader");
  const auto uri = offered->generate_uri_for_copy();
  Require(!uri.empty(), "serve stock snapshot reader");

  const auto path = root.Path() / "copy";
  const auto returned = root.Path() / "returned";
  if (stock) {
    RunChild(fixture, {"round-trip-snapshot-fixture", path.string(), uri, stock, returned.string()});
  } else {
    RunChild(fixture, {"copy-snapshot-fixture", "local://" + path.string(), uri});
  }

  Require(source.close(offered) == 0, "close stock source reader");

  braft::LocalSnapshotStorage copy((stock ? returned : path).string());
  Require(copy.init() == 0, "reopen copied snapshot with stock braft");
  auto* reader = copy.open();
  Require(reader != nullptr, "open copied snapshot reader");
  braft::SnapshotMeta copied;
  Require(reader->load_meta(&copied) == 0 && copied.SerializeAsString() == meta.SerializeAsString(),
          "preserve stock snapshot position and voters");
  braft::LocalFileMeta copied_file;
  Require(reader->get_file_meta("nested/state", &copied_file) == 0 &&
              copied_file.source() == braft::FILE_SOURCE_LOCAL && copied_file.user_meta() == file.user_meta() &&
              copied_file.checksum() == file.checksum(),
          "preserve stock file metadata");
  std::ifstream input(std::filesystem::path(reader->get_path()) / "nested/state", std::ios::binary);
  const std::string bytes{std::istreambuf_iterator<char>(input), {}};
  Require(bytes == payload, "preserve stock snapshot bytes");
  Require(copy.close(reader) == 0, "close copied snapshot reader");
}

void BootstrapHandoff(const char* fixture) {
  for (int index : {0, 42}) {
    TempDirectory root;
    StockServer server;
    const auto peer = server.Peer();
    RunChild(fixture, {"bootstrap-fixture", root.Path().string(), peer.to_string(), std::to_string(index)});

    StockState app;
    StockNode node(peer, root.Path(), {}, app, 120);
    const auto term = app.applied.WaitForLeader();
    Require(term > 1, "elect from the bootstrap term");
    node.Submit(term, "after bootstrap");
    if (index != 0) {
      app.applied.WaitForData({"checkpoint\n", "after bootstrap"});
    } else {
      app.applied.WaitForData({"after bootstrap"});
    }
  }
}

#ifdef QUORUMKIT_BRAFT_MERGED_META
constexpr int kStockMetadataUnavailable = 77;

bool HasStockMetadata(const char* scheme) {
  // Service registration initializes the stock storage extensions.
  StockServer server;
  if (braft::meta_storage_extension()->Find(scheme)) {
    return true;
  }

  std::cout << "Stock braft does not register " << scheme << '\n';
  return false;
}

int BootstrapSharedMetadataHandoff(const char* fixture, bool mixed) {
  if (!HasStockMetadata(mixed ? "local-mixed" : "local-merged")) {
    return kStockMetadataUnavailable;
  }

  TempDirectory root;
  StockServer server;
  const auto peer = server.Peer();
  const compat::StorageDirectories paths{.log = root.Path() / "log",
                                         .raft_meta = root.Path() / "raft_meta",
                                         .snapshot = root.Path() / "snapshot",
                                         .merged_raft_meta = mixed ? root.Path() / "db" : std::filesystem::path{}};
  for (const auto* path : {&paths.log, &paths.raft_meta, &paths.snapshot, &paths.merged_raft_meta}) {
    if (!path->empty()) {
      std::filesystem::create_directory(*path);
    }
  }

  const auto uri = mixed ? "local-mixed://merged_path=" + paths.merged_raft_meta.string() +
                               "&&single_path=" + paths.raft_meta.string()
                         : "local-merged://" + paths.raft_meta.string();
  RunChild(fixture, {"bootstrap-fixture", root.Path().string(), peer.to_string(), "42", uri});

  StockState app;
  StockNode node(peer, paths, {}, app, 120, uri);
  const auto term = app.applied.WaitForLeader();
  Require(term > 1, "elect with shared metadata and a bootstrap snapshot");
  node.Submit(term, "after bootstrap");
  app.applied.WaitForData({"checkpoint\n", "after bootstrap"});
  return 0;
}

compat::StorageDirectories MetadataPaths(const std::filesystem::path& root, bool mixed) {
  return {.log = root / "entries",
          .raft_meta = root / (mixed ? "flat" : "leveldb"),
          .snapshot = root / "images",
          .merged_raft_meta = mixed ? root / "leveldb" : std::filesystem::path{}};
}

// Stock braft keeps the shared database open until process exit.
void RunStockMetadata(char* binary, const std::filesystem::path& path, const braft::PeerId& peer, uint64_t prior_term,
                      bool mixed) {
  RunChild(binary, {mixed ? "stock-mixed" : "stock-merged", path.string(), butil::endpoint2str(peer.addr).c_str(),
                    std::to_string(prior_term)});
}

void WriteStockMetadata(const std::filesystem::path& root, const char* address, uint64_t prior_term, bool mixed) {
  butil::EndPoint endpoint;
  Require(butil::str2endpoint(address, &endpoint) == 0, "parse stock braft address");
  StockServer server(endpoint);
  const auto peer = server.Peer();

  StockState app;
  const bool rollback = prior_term != 0;
  const auto paths = MetadataPaths(root, mixed);
  auto uri = mixed ? "local-mixed://merged_path=" + paths.merged_raft_meta.string() +
                         "&&single_path=" + paths.raft_meta.string()
                   : "local-merged://" + paths.raft_meta.string();
  StockNode stock(peer, paths, rollback ? std::vector<braft::PeerId>{} : std::vector{peer}, app, 120, std::move(uri));
  const auto term = app.applied.WaitForLeader();
  Require(term > prior_term, "check stock braft term after reopen");
  const std::string data = rollback ? "rollback write" : "stock write";
  stock.Submit(term, data);
  if (rollback) {
    app.applied.WaitForData({"stock write", "quorumkit write", data});
  } else {
    app.applied.WaitForData({data});
  }
}

braft::PeerId StockMetadataPeer() {
  butil::EndPoint address;
  Require(butil::str2endpoint("127.0.0.1:0", &address) == 0, "parse loopback address");
  {
    const butil::fd_guard socket(butil::tcp_listen(address));
    Require(socket >= 0 && butil::get_local_side(socket, &address) == 0, "reserve braft port");
  }

  return braft::PeerId(address, 7);
}

uint64_t WriteWithQuorumKit(const compat::FollowerOptions& options, uint64_t prior_term) {
  std::error_code error;
  std::vector<std::string> applied;
  auto driver = compat::Driver::Open(
      options, {.election_timeout_ms = 100, .election_jitter_ms = 0, .heartbeat_ms = 10}, 0,
      [&](auto, const auto& entry) {
        if (entry.type == compat::EntryType::kData) {
          applied.push_back(entry.payload);
        }

        return std::error_code{};
      },
      error);
  Check(error, "open QuorumKit on stock braft files");
  Require(driver != nullptr, "open QuorumKit on stock braft files");
  Check(driver->Tick(100), "elect QuorumKit using the shared store");
  compat::ReplicaView view;
  Check(driver->GetView(view), "read the new term");
  Require(view.leader_ready && view.status.hard_state.term > prior_term, "advance from the persisted stock term");
  quorumkit::LogPosition position;
  Check(driver->Submit(100, view.status.hard_state.term, "quorumkit write", position), "write using QuorumKit");
  Require(applied == std::vector<std::string>{"stock write", "quorumkit write"}, "apply both writes");
  return view.status.hard_state.term;
}

void MergedMetaHandoff(char* binary) {
  TempDirectory root;
  const auto paths = MetadataPaths(root.Path(), false);
  const auto peer = StockMetadataPeer();
  RunStockMetadata(binary, root.Path(), peer, 0, false);

  compat::FollowerOptions options{.data_directory = {},
                                  .group_id = kGroup,
                                  .local_peer = peer.to_string(),
                                  .snapshot_voters = {},
                                  .storage_directories = paths,
                                  .merged_meta_key = "interop_7"};
  std::error_code error;
  auto flat = options;
  flat.merged_meta_key.reset();
  Require(!compat::FollowerReceiver::Open(flat, error) && error == std::errc::invalid_argument,
          "reject opening a merged metadata directory as a flat file store");

  auto damaged = options;
  const auto damaged_path = root.Path() / "damaged-leveldb";
  std::filesystem::copy(paths.raft_meta, damaged_path, std::filesystem::copy_options::recursive);
  std::filesystem::remove(damaged_path / "CURRENT");
  damaged.storage_directories->raft_meta = damaged_path;
  Require(!compat::FollowerReceiver::Open(damaged, error) && error, "reject an incomplete database");
  Require(!std::filesystem::exists(damaged_path / "CURRENT"), "do not create a replacement database");

  auto wrong_key = options;
  wrong_key.merged_meta_key = "missing_7";
  Require(!compat::FollowerReceiver::Open(wrong_key, error) && error == std::errc::illegal_byte_sequence,
          "reject a nonempty log without its metadata row");

  auto other = options;
  other.group_id = "other";
  other.snapshot_voters.peers = {other.local_peer};
  other.storage_directories->log = root.Path() / "other-log";
  other.storage_directories->snapshot.clear();
  std::filesystem::create_directory(other.storage_directories->log);
  auto duplicate = other;
  duplicate.storage_directories->log = root.Path() / "duplicate-log";
  std::filesystem::create_directory(duplicate.storage_directories->log);
  other.merged_meta_key = "other_7";

  uint64_t term;
  {
    auto follower = compat::FollowerReceiver::Open(options, error);
    Check(error, "recover stock braft vote");
    Require(follower != nullptr, "open stock braft follower");
    quorumkit::Status status;
    Check(follower->GetStatus(status), "read stock braft vote");
    Require(status.hard_state.term > 1 && status.hard_state.has_vote, "recover term and vote from the merged store");
    term = status.hard_state.term;

    Require(!compat::FollowerReceiver::Open(duplicate, error) && error == std::errc::device_or_resource_busy,
            "reject a second owner for the same row");
  }

  auto isolated = compat::FollowerReceiver::Open(other, error);
  Check(error, "open another row in the merged store");
  Require(isolated != nullptr, "open another replica");
  quorumkit::Status status;
  Check(isolated->BeginCampaign(status), "persist another replica's vote");
  Require(status.hard_state.term == 1 && status.hard_state.has_vote, "keep the rows separate");

  const auto migrated_term = WriteWithQuorumKit(options, term);
  isolated.reset();
  RunStockMetadata(binary, root.Path(), peer, migrated_term, false);
}

void MixedMetaHandoff(char* binary) {
  TempDirectory root;
  const auto paths = MetadataPaths(root.Path(), true);
  const auto peer = StockMetadataPeer();
  RunStockMetadata(binary, root.Path(), peer, 0, true);

  compat::HardState stock;
  Check(compat::LoadHardState(paths.raft_meta, stock), "read stock braft flat metadata");
  Require(stock.term > 1 && stock.voted_for == peer.to_string(), "check the stock vote in mixed storage");

  const auto migrated_term = WriteWithQuorumKit({.data_directory = {},
                                                 .group_id = kGroup,
                                                 .local_peer = peer.to_string(),
                                                 .snapshot_voters = {},
                                                 .storage_directories = paths,
                                                 .merged_meta_key = "interop_7"},
                                                static_cast<uint64_t>(stock.term));
  compat::HardState migrated;
  Check(compat::LoadHardState(paths.raft_meta, migrated), "read migrated flat metadata");
  Require(migrated.term == static_cast<int64_t>(migrated_term) && migrated.voted_for == peer.to_string(),
          "persist the vote in mixed storage");
  RunStockMetadata(binary, root.Path(), peer, migrated_term, true);
}

void RecoverMixedMeta() {
  TempDirectory root;
  const auto path = root.Path();
  const compat::StorageDirectories paths{
      .log = path / "entries", .raft_meta = path / "flat", .snapshot = {}, .merged_raft_meta = path / "leveldb"};
  for (const auto* directory : {&paths.log, &paths.raft_meta, &paths.merged_raft_meta}) {
    std::filesystem::create_directory(*directory);
  }

  constexpr const char* local = "127.0.0.1:8401:7";
  constexpr const char* first = "127.0.0.1:8402:7";
  constexpr const char* second = "127.0.0.1:8403:7";
  const compat::FollowerOptions mixed{.data_directory = {},
                                      .group_id = kGroup,
                                      .local_peer = local,
                                      .snapshot_voters = {.peers = {local, first, second}, .old_peers = {}},
                                      .storage_directories = paths,
                                      .merged_meta_key = "interop_7"};
  auto merged = mixed;
  merged.storage_directories->raft_meta = paths.merged_raft_meta;
  merged.storage_directories->merged_raft_meta.clear();

  const auto open = [](const compat::FollowerOptions& options) {
    std::error_code error;
    auto replica = compat::FollowerReceiver::Open(options, error);
    Check(error, "open metadata for recovery");
    Require(replica != nullptr, "recover replica");
    return replica;
  };

  const auto request_vote = [&](compat::FollowerReceiver& replica, int64_t term, const char* candidate, bool& granted) {
    braft::RequestVoteRequest request;
    request.set_group_id(kGroup);
    request.set_peer_id(local);
    request.set_server_id(candidate);
    request.set_term(term);
    request.set_last_log_term(0);
    request.set_last_log_index(0);
    std::string response;
    return replica.RequestVote(request.SerializeAsString(), response, &granted);
  };

  const auto vote = [&](compat::FollowerReceiver& replica, int64_t term, const char* candidate) {
    bool granted = false;
    Check(request_vote(replica, term, candidate, granted), "request vote");
    return granted;
  };

  const auto check_flat = [&](int64_t term, const char* candidate) {
    compat::HardState state;
    Check(compat::LoadHardState(paths.raft_meta, state), "read flat metadata");
    Require(state.term == term && state.voted_for == candidate, "check term and vote in flat metadata");
  };

  Check(compat::SaveHardState(paths.raft_meta, {.term = 3, .voted_for = first}), "seed flat metadata");
  {
    auto replica = open(mixed);
    Require(!vote(*replica, 3, second), "keep the vote from the flat file");
  }
  {
    auto replica = open(merged);
    Require(!vote(*replica, 3, second), "repair the merged store");
    Require(vote(*replica, 4, second), "put a newer vote in the merged store");
  }
  {
    auto replica = open(mixed);
    Require(!vote(*replica, 4, first), "keep the vote from the merged store");
    check_flat(4, second);
    Require(vote(*replica, 5, first), "vote with mixed metadata");
    check_flat(5, first);
  }
  {
    auto replica = open(merged);
    Require(!vote(*replica, 5, second), "persist the same vote in the merged store");
  }

  Check(compat::SaveHardState(paths.raft_meta, {.term = 5, .voted_for = {}}), "clear one side of a vote");
  open(mixed);
  check_flat(5, first);

  {
    auto replica = open(mixed);
    const auto file = paths.raft_meta / "raft_meta";
    const auto backup = paths.raft_meta / "backup";
    std::filesystem::rename(file, backup);
    std::filesystem::create_directory(file);
    bool granted = false;
    Require(request_vote(*replica, 6, second, granted) && !granted, "do not grant a vote after a file write fails");
    quorumkit::Status status;
    Require(bool(replica->GetStatus(status)), "stop after the required metadata write fails");
    std::filesystem::remove(file);
    std::filesystem::rename(backup, file);
  }
  {
    auto replica = open(merged);
    quorumkit::Status status;
    Check(replica->GetStatus(status), "read the merged term after the failed write");
    Require(status.hard_state.term == 5, "leave LevelDB unchanged when the flat write fails");
  }

  Check(compat::SaveHardState(paths.raft_meta, {.term = 5, .voted_for = second}), "write a conflicting vote");
  std::error_code error;
  Require(!compat::FollowerReceiver::Open(mixed, error) && error == std::errc::state_not_recoverable,
          "refuse two votes in the same term");
  check_flat(5, second);
  Require(!vote(*open(merged), 5, second), "leave the merged vote unchanged");
}
#endif

void RollingHandoff() {
  TempDirectory root;
  const auto leader_path = root.Path() / "leader";
  const auto follower_path = root.Path() / "follower";
  const auto handoff_path = root.Path() / "handoff";
  const compat::StorageDirectories handoff_storage{.log = root.Path() / "handoff-entries",
                                                   .raft_meta = root.Path() / "handoff-votes",
                                                   .snapshot = root.Path() / "handoff-images"};
  std::filesystem::create_directory(leader_path);
  std::filesystem::create_directory(follower_path);
  std::filesystem::create_directory(handoff_path);

  StockServer leader_server;
  StockServer follower_server;
  auto handoff_server = std::make_unique<StockServer>();
  const auto leader_peer = leader_server.Peer();
  const auto follower_peer = follower_server.Peer();
  const auto handoff_peer = handoff_server->Peer();
  const std::vector voters{leader_peer, follower_peer, handoff_peer};
  StockState leader_state;
  StockState follower_state;
  StockNode leader(leader_peer, leader_path, voters, leader_state, 1000);
  StockNode follower(follower_peer, follower_path, voters, follower_state, 4000);

  std::vector<std::string> expected{"before migration"};
  uint64_t initial_term;
  {
    StockState handoff_state;
    StockNode handoff(handoff_peer, handoff_storage, voters, handoff_state, 4000);
    initial_term = leader_state.applied.WaitForLeader();
    leader.Submit(initial_term, expected.back());
    handoff_state.applied.WaitForData(expected);
  }
  handoff_server.reset();

  expected.push_back("while the replica is offline");
  leader.Submit(initial_term, expected.back());
  leader_state.applied.WaitForData(expected);
  follower_state.applied.WaitForData(expected);

  uint64_t migrated_term;
  uint64_t resumed_term;
  {
    std::error_code error;
    auto runtime = compat::LiveRuntime::Start(
        {.listen = butil::endpoint2str(handoff_peer.addr).c_str(),
         .authorize = [](auto, const auto& address) { return address.remote_ip == "127.0.0.1"; }},
        error);
    Check(error, "rebind the migrating peer's address");

    Applied applied;
    auto replica = compat::LiveReplica::Open(
        runtime,
        {.replica = {.data_directory = handoff_path,
                     .group_id = kGroup,
                     .local_peer = handoff_peer.to_string(),
                     .snapshot_voters = {},
                     .storage_directories = handoff_storage},
         .driver = {.election_timeout_ms = 4000, .election_jitter_ms = 0, .heartbeat_ms = 60}},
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
    Check(error, "reopen the stock voter with QuorumKit");

    auto other_storage = handoff_storage;
    other_storage.raft_meta = root.Path() / "other-votes";
    std::filesystem::create_directory(other_storage.raft_meta);
    const auto duplicate = compat::LiveReplica::Open(runtime,
                                                     {.replica = {.data_directory = root.Path() / "other",
                                                                  .group_id = "other",
                                                                  .local_peer = handoff_peer.to_string(),
                                                                  .snapshot_voters = {},
                                                                  .storage_directories = std::move(other_storage)}},
                                                     {.apply = [](auto, const auto&) { return std::error_code{}; },
                                                      .load = {},
                                                      .capture = {},
                                                      .view = {},
                                                      .failed = {}},
                                                     error);
    Require(!duplicate && error == std::errc::resource_unavailable_try_again, "lock the configured snapshot store");

    applied.WaitForData(expected);

    leader.TransferTo(handoff_peer);
    migrated_term = applied.WaitForLeader(initial_term);
    expected.push_back("from the migrated leader");
    Submit(*replica, migrated_term, expected.back());
    applied.WaitForData(expected);
    leader_state.applied.WaitForData(expected);
    follower_state.applied.WaitForData(expected);

    RunCommand(
        *replica,
        [migrated_term, target = leader_peer.to_string()](auto& driver, auto now) {
          return driver.TransferLeadership(now, migrated_term, target);
        },
        "transfer back to the stock leader");
    resumed_term = leader_state.applied.WaitForLeader(migrated_term);
    replica->RequestStop();
    replica->Join();
  }

  expected.push_back("while rolling back");
  leader.Submit(resumed_term, expected.back());
  leader_state.applied.WaitForData(expected);
  follower_state.applied.WaitForData(expected);

  StockServer rollback_server(handoff_peer.addr);
  StockState recovered;
  StockNode rolled_back(handoff_peer, handoff_storage, {}, recovered, 4000);
  recovered.applied.WaitForData(expected);

  expected.push_back("after rollback");
  leader.Submit(resumed_term, expected.back());
  leader_state.applied.WaitForData(expected);
  follower_state.applied.WaitForData(expected);
  recovered.applied.WaitForData(expected);
}

}  // namespace

int main(int argc, char** argv) {
  try {
    logging::SetMinLogLevel(logging::BLOG_WARNING);
    Require(!GFLAGS_NAMESPACE::SetCommandLineOption("raft_enable_leader_lease", "false").empty(),
            "disable braft leader leases");
    if (argc == 3 && std::string_view(argv[1]) == "cli-client") {
      StockCliClient(argv[2]);
      StockCliReset(argv[2]);
      return 0;
    }

    if (argc == 2 && std::string_view(argv[1]) == "peer-addresses") {
      RouteSamePeerOnBothAddressFamilies();
      DownloadSnapshot(SnapshotDownload::kIPv4Egress);
      DownloadSnapshot(SnapshotDownload::kIPv6Egress);
      return 0;
    }

    if (argc == 2 && std::string_view(argv[1]) == "snapshot-stop") {
      DownloadSnapshot(SnapshotDownload::kStop);
      DownloadSnapshot(SnapshotDownload::kStopWaiting);
      DownloadSnapshot(SnapshotDownload::kFailWaiting);
      return 0;
    }

    if (argc == 2 && std::string_view(argv[1]) == "overlap-appends") {
      OverlapAppendsToStock();
      return 0;
    }

    if (argc == 2 && std::string_view(argv[1]) == "snapshot-retry") {
      DownloadSnapshot(SnapshotDownload::kRetry);
      DownloadSnapshot(SnapshotDownload::kExpire);
      DownloadSnapshot(SnapshotDownload::kLocalLimit);
      return 0;
    }

    if (argc == 3 && std::string_view(argv[1]) == "copy-stock-snapshot") {
      CopyStockSnapshot(argv[2]);
      return 0;
    }

    if (argc == 3 && std::string_view(argv[1]) == "round-trip-stock-snapshot") {
      CopyStockSnapshot(argv[2], argv[0]);
      return 0;
    }

    if (argc == 4 && std::string_view(argv[1]) == "copy-snapshot-fixture") {
      CopySnapshotFixture(argv[2], argv[3]);
      return 0;
    }

    if (argc == 3 && std::string_view(argv[1]) == "bootstrap-handoff") {
      BootstrapHandoff(argv[2]);
      return 0;
    }

#ifdef QUORUMKIT_BRAFT_MERGED_META
    if (argc == 3 && std::string_view(argv[1]) == "bootstrap-merged-meta-handoff") {
      return BootstrapSharedMetadataHandoff(argv[2], false);
    }

    if (argc == 3 && std::string_view(argv[1]) == "bootstrap-mixed-meta-handoff") {
      return BootstrapSharedMetadataHandoff(argv[2], true);
    }

    if (argc == 5) {
      const std::string_view mode = argv[1];
      Require(mode == "stock-merged" || mode == "stock-mixed", "unknown metadata scenario");
      WriteStockMetadata(argv[2], argv[3], std::stoull(argv[4]), mode == "stock-mixed");
      return 0;
    }

    if (argc == 2 && std::string_view(argv[1]) == "merged-meta-handoff") {
      if (!HasStockMetadata("local-merged")) {
        return kStockMetadataUnavailable;
      }

      MergedMetaHandoff(argv[0]);
      return 0;
    }

    if (argc == 2 && std::string_view(argv[1]) == "mixed-meta-handoff") {
      if (!HasStockMetadata("local-mixed")) {
        return kStockMetadataUnavailable;
      }

      MixedMetaHandoff(argv[0]);
      return 0;
    }

    if (argc == 2 && std::string_view(argv[1]) == "mixed-meta-recovery") {
      RecoverMixedMeta();
      return 0;
    }
#endif

    if (argc == 2 && std::string_view(argv[1]) == "rolling-handoff") {
      RollingHandoff();
    } else {
      Require(argc == 1, "unknown interop scenario");
      VoteDisruptionWireFields();
      ConflictHintWireField();
      TransferReleaseWireField();
      LimitServedSnapshotBytes();
      ServeExternalSnapshot();
      AttachListener();
      AuthenticateRaftAndSnapshot();
      ReserveRouteBeforePrepare();
      LimitWaitingRpcBytes();
      ReadOnlyWhenQueueFull();
      CloseSnapshotBackendOnStop();
      VoterChangeCompletion();
      MixedPeers();
      DiskHandoff();
    }
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
