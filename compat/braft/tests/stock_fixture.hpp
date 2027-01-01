#ifndef QUORUMKIT_BRAFT_TESTS_STOCK_FIXTURE_HPP
#define QUORUMKIT_BRAFT_TESTS_STOCK_FIXTURE_HPP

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

namespace stock_test {

using namespace std::chrono_literals;
namespace compat = quorumkit::braft;
using compat::test::RunChild;

inline constexpr const char* kGroup = "interop";
inline constexpr auto kWait = 10s;

inline void Require(bool ok, const char* action) {
  if (!ok) {
    throw std::runtime_error(action);
  }
}

inline void Check(std::error_code error, const char* action) {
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

  void Restore(std::vector<std::string> entries) {
    std::scoped_lock lock(mutex_);
    data_ = std::move(entries);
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

inline void RunCommand(compat::LiveReplica& replica,
                       std::function<std::error_code(compat::Driver&, compat::TimeMs)> command, const char* action) {
  auto done = std::make_shared<std::promise<std::error_code>>();
  auto result = done->get_future();
  Require(replica.Post(
              [done, command = std::move(command)](auto& driver, auto now) { done->set_value(command(driver, now)); }),
          action);
  Require(result.wait_for(kWait) == std::future_status::ready, action);
  Check(result.get(), action);
}

inline void Submit(compat::LiveReplica& replica, uint64_t term, std::string_view data) {
  RunCommand(
      replica,
      [term, data = std::string(data)](auto& driver, auto now) {
        quorumkit::raft::LogPosition position;
        return driver.Submit(now, term, data, position);
      },
      "submit to QuorumKit");
}

inline std::optional<std::string> QueryLeader(const std::string& address, std::string_view group,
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

inline std::string ReserveDualStackAddress() {
  butil::EndPoint listen;
  Require(butil::str2endpoint("[::]:0", &listen) == 0, "parse dual-stack listener");
  const butil::fd_guard socket(butil::tcp_listen(listen));
  Require(socket >= 0 && butil::get_local_side(socket, &listen) == 0, "reserve dual-stack port");
  return butil::endpoint2str(listen).c_str();
}

// shared_groups.cpp
void SharedGroups();

// stock_rpc.cpp
void AttachListener();
void RouteSamePeerOnBothAddressFamilies();
void AuthenticateRaftAndSnapshot();
void ReserveRouteBeforePrepare();
void LimitWaitingRpcBytes();
void ReadOnlyWhenQueueFull();
void CloseSnapshotBackendOnStop();
void VoterChangeCompletion();

// stock_snapshots.cpp
enum class SnapshotDownload {
  kRetry,
  kExpire,
  kTooLarge,
  kStop,
  kLocalLimit,
  kStopWaiting,
  kFailWaiting,
  kIPv4Egress,
  kIPv6Egress
};

void ObserveCapture();
void LimitServedSnapshotBytes();
void ServeExternalSnapshot();
void DownloadSnapshot(SnapshotDownload scenario);
void SnapshotHandoff(const char* stock, const char* shim);
void CopySnapshotFixture(const char* path, const char* uri);
void CopyStockSnapshot(const char* fixture, const char* stock = nullptr);

// stock_handoff.cpp
void DiskHandoff();
void BootstrapHandoff(const char* fixture);
void RollingHandoff();
void NodeHandoff(const char* shim);
#ifdef QUORUMKIT_BRAFT_MERGED_META
inline constexpr int kStockMetadataUnavailable = 77;
bool HasStockMetadata(const char* scheme);
int BootstrapSharedMetadataHandoff(const char* fixture, bool mixed);
void WriteStockMetadata(const std::filesystem::path& root, const char* address, uint64_t prior_term, bool mixed);
void MergedMetaHandoff(char* binary);
void MixedMetaHandoff(char* binary);
void RecoverMixedMeta();
#endif

}  // namespace stock_test

#endif
