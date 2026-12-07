#include <braft/raft.h>
#include <braft/snapshot.h>
#include <brpc/server.h>
#include <butil/fd_guard.h>
#include <butil/logging.h>
#include <gflags/gflags.h>

#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <iterator>
#include <mutex>
#include <stdexcept>
#include <utility>

#include "quorumkit/braft/live_replica.hpp"

namespace {

using namespace std::chrono_literals;
namespace compat = quorumkit::braft;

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
  StockServer() {
    Require(butil::str2endpoint("127.0.0.1:0", &address_) == 0, "parse braft listen address");
    {
      const butil::fd_guard socket(butil::tcp_listen(address_));
      Require(socket >= 0 && butil::get_local_side(socket, &address_) == 0, "reserve braft listen port");
    }

    Require(braft::add_service(&server_, address_) == 0, "register stock braft services");
    brpc::ServerOptions options;
    options.has_builtin_services = false;
    Require(server_.Start(address_, &options) == 0, "listen on braft port");
  }

  ~StockServer() {
    server_.Stop(0);
    server_.Join();
  }

  braft::PeerId Peer() const { return braft::PeerId(address_, 7); }

 private:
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

  uint64_t WaitForLeader() {
    std::unique_lock lock(mutex_);
    Require(ready_.wait_for(lock, kWait, [&] { return term_ > 0; }), "wait for leader");
    return term_;
  }

  void Observe(const compat::ReplicaView& view) {
    std::scoped_lock lock(mutex_);
    if (view.leader_ready) {
      term_ = view.status.hard_state.term;
    }

    two_voters_ = !view.changing_voters && view.voters.peers.size() == 2 && view.configuration_index <= view.applied;
    ready_.notify_all();
  }

  void WaitForTwoVoters() {
    std::unique_lock lock(mutex_);
    Require(ready_.wait_for(lock, kWait, [&] { return two_voters_; }), "commit two-voter configuration");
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
};

class StockState final : public braft::StateMachine {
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
            StockState& app, int timeout_ms)
      : node_(kGroup, peer) {
    braft::NodeOptions options;
    options.initial_conf = braft::Configuration(voters);
    options.fsm = &app;
    options.log_uri = "local://" + (path / "log").string();
    options.raft_meta_uri = "local://" + (path / "raft_meta").string();
    options.snapshot_uri = "local://" + (path / "snapshot").string();
    options.snapshot_interval_s = 0;
    options.election_timeout_ms = timeout_ms;
    options.disable_cli = true;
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

void MixedPeers() {
  TempDirectory root;
  const auto stock_path = root.Path() / "stock";
  std::filesystem::create_directory(stock_path);
  StockServer server;
  const auto braft_peer = server.Peer();

  std::error_code error;
  auto runtime = compat::LiveRuntime::Start(
      {.listen = "127.0.0.1:0",
       .authorize = [](auto, const auto& address) { return address.remote_ip == "127.0.0.1"; }},
      error);
  Check(error, "listen on QuorumKit port");
  const auto local = runtime->Address() + ":7";

  const std::string first("quorumkit\0write", 15);
  StockState stock_state;
  Applied applied;
  auto replica =
      compat::LiveReplica::Open(runtime,
                                {.replica = {.data_directory = root.Path() / "quorumkit",
                                             .group_id = kGroup,
                                             .local_peer = local,
                                             .snapshot_voters = {.peers = {local}, .old_peers = {}}},
                                 .driver = {.election_timeout_ms = 1000, .election_jitter_ms = 0, .heartbeat_ms = 60}},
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
  Check(error, "open mixed QuorumKit replica");
  const auto first_term = applied.WaitForLeader();
  RunCommand(
      *replica,
      [first_term, &first](auto& driver, auto now) {
        quorumkit::LogPosition position;
        return driver.Submit(now, first_term, first, position);
      },
      "submit to QuorumKit");
  applied.WaitForData({first});
  RunCommand(
      *replica,
      [&first](auto& driver, auto now) {
        return driver.SaveSnapshot(now, [&first](const auto& directory, auto& files) {
          std::ofstream file(directory / "state", std::ios::binary);
          file.write(first.data(), first.size());
          file.close();
          files.push_back({.name = "state", .user_meta = {}, .source = {}, .checksum = {}});
          return file ? std::error_code{} : std::make_error_code(std::errc::io_error);
        });
      },
      "publish QuorumKit snapshot");

  StockNode stock(braft_peer, stock_path, {braft_peer, braft::PeerId(local)}, stock_state, 30000);
  RunCommand(
      *replica,
      [first_term, &local, &braft_peer](auto& driver, auto now) {
        return driver.ChangeVoters(now, first_term, {local, braft_peer.to_string()});
      },
      "add a stock braft voter");
  stock_state.applied.WaitForData({first});
  applied.WaitForTwoVoters();

  RunCommand(
      *replica,
      [first_term, &braft_peer](auto& driver, auto now) {
        return driver.TransferLeadership(now, first_term, braft_peer.to_string());
      },
      "transfer to stock braft");
  const auto stock_term = stock_state.applied.WaitForLeader();
  Require(stock_term > first_term, "check transferred term");

  const std::string second("stock\0write", 11);
  stock.Submit(stock_term, second);
  stock_state.applied.WaitForData({first, second});
  applied.WaitForData({first, second});
  replica->RequestStop();
  replica->Join();
}

void DiskHandoff() {
  TempDirectory root;
  StockServer server;
  const auto peer = server.Peer();
  uint64_t original_term;
  {
    StockState app;
    StockNode stock(peer, root.Path(), {peer}, app, 120);
    original_term = app.applied.WaitForLeader();
    stock.Submit(original_term, "stock write");
    app.applied.WaitForData({"stock write"});
  }

  uint64_t migrated_term;
  {
    std::error_code error;
    std::vector<std::string> data;
    auto driver = compat::Driver::Open(
        {.data_directory = root.Path(), .group_id = kGroup, .local_peer = peer.to_string(), .snapshot_voters = {}},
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

    quorumkit::LogPosition position;
    Check(driver->Submit(100, migrated_term, "quorumkit write", position), "write QuorumKit proposal");
    Require(driver->AppliedIndex() == position.index, "apply QuorumKit proposal");
  }

  StockState recovered;
  StockNode stock(peer, root.Path(), {}, recovered, 120);
  Require(recovered.applied.WaitForLeader() > migrated_term, "check rollback term");
  recovered.applied.WaitForData({"stock write", "quorumkit write"});
}

}  // namespace

int main() {
  try {
    logging::SetMinLogLevel(logging::BLOG_WARNING);
    Require(!GFLAGS_NAMESPACE::SetCommandLineOption("raft_enable_leader_lease", "false").empty(),
            "disable braft leader leases");
    MixedPeers();
    DiskHandoff();
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
