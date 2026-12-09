#include <braft/raft.h>
#ifdef QUORUMKIT_BRAFT_FILE_SYSTEM
#include <braft/file_system_adaptor.h>
#endif
#ifdef QUORUMKIT_BRAFT_FILE_COPIER
#include <braft/remote_file_copier.h>
#endif
#include <braft/storage.h>
#include <brpc/server.h>
#include <butil/fd_guard.h>
#include <butil/time.h>
#include <gflags/gflags.h>
#include <sys/file.h>

#include <algorithm>
#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <iostream>
#include <limits>
#include <map>
#include <mutex>
#include <optional>
#include <sstream>
#include <thread>
#include <utility>

#include "quorumkit/braft/election_timing.hpp"
#include "quorumkit/braft/hard_state.hpp"
#include "quorumkit/braft/node_startup.hpp"
#include "quorumkit/braft/segment_log.hpp"
#ifdef QUORUMKIT_BRAFT_LOG_ENTRIES
#include <braft/configuration_manager.h>
#include <braft/log_entry.h>
#endif
#ifdef QUORUMKIT_BRAFT_SEGMENT_READER
#include <braft/log.h>
#endif
#ifdef QUORUMKIT_BRAFT_CPP_SNAPSHOTS
#include <braft/local_file_meta.pb.h>
#include <braft/raft.pb.h>
#include <braft/snapshot_throttle.h>
#ifdef QUORUMKIT_BRAFT_SNAPSHOT_META_TABLE
#include <braft/snapshot.h>

#include "child_process.hpp"
#endif

#include "quorumkit/braft/rpc.hpp"
#include "quorumkit/braft/snapshot_files.hpp"
#include "quorumkit/braft/snapshot_manifest.hpp"
#endif

namespace {

using namespace std::chrono_literals;
constexpr auto kWait = 10s;

class DataDirectory {
 public:
  DataDirectory() {
    auto pattern = (std::filesystem::temp_directory_path() / "quorumkit-braft-node.XXXXXX").string();
    assert(mkdtemp(pattern.data()));
    path_ = std::move(pattern);
  }

  ~DataDirectory() { std::filesystem::remove_all(path_); }

  braft::NodeOptions Options(braft::StateMachine& machine) const {
    braft::NodeOptions options;
    options.fsm = &machine;
    options.log_uri = "local://" + (path_ / "log").string();
    options.raft_meta_uri = "local://" + (path_ / "raft_meta").string();
    options.election_timeout_ms = 300;
    return options;
  }

  const std::filesystem::path& Path() const { return path_; }

  std::string SnapshotUri() const { return "local://" + (path_ / "snapshot").string(); }

 private:
  std::filesystem::path path_;
};

class Server {
 public:
  explicit Server(const std::function<void(butil::EndPoint)>& before_first_listen = {}) {
    brpc::ServerOptions options;
    options.has_builtin_services = false;
    for (int attempt = 0; attempt < 8; ++attempt) {
      assert(butil::str2endpoint("127.0.0.1:0", &address_) == 0);
      {
        const butil::fd_guard socket(butil::tcp_listen(address_));
        assert(socket >= 0 && butil::get_local_side(socket, &address_) == 0);
      }

      assert(braft::add_service(&server_, address_) == 0);
      if (attempt == 0 && before_first_listen) {
        before_first_listen(address_);
      }

      if (server_.Start(address_, &options) == 0) {
        return;
      }

      // The probe socket can lose its port before brpc binds it.
      server_.ClearServices();
    }

    assert(false && "Cannot start the braft listener");
  }

  braft::PeerId peer() const { return braft::PeerId(address_, 7); }

 private:
  butil::EndPoint address_;
  brpc::Server server_;
};

class Done final : public braft::Closure {
 public:
  void Run() override { finished_.set_value(status().error_code()); }

  int Result() {
    auto future = finished_.get_future();
    assert(future.wait_for(kWait) == std::future_status::ready);
    return future.get();
  }

 private:
  std::promise<int> finished_;
};

class App : public braft::StateMachine {
 public:
  explicit App(std::vector<std::string> seed = {}) : data_(std::move(seed)) {}

  void on_apply(braft::Iterator& records) override {
    for (; records.valid(); records.next()) {
      auto* done = records.done();
      const auto bytes = records.data().to_string();
      if (bytes == "fail") {
        records.set_error_and_rollback(1);
        return;
      }

      if (applying) {
        applying(records.index());
      }

      {
        std::scoped_lock lock(mutex_);
        data_.push_back(bytes);
        if (following_) {
          leaders_at_apply_[bytes] = *following_;
        }

        ready_.notify_all();
      }

      if (done) {
        assert(dynamic_cast<Done*>(done));
        done->Run();
      }
    }
  }

  void on_configuration_committed(const braft::Configuration& voters, int64_t index) override {
    assert(index > 0);
    std::scoped_lock lock(mutex_);
    voters_ = voters.size();
#ifdef QUORUMKIT_BRAFT_CPP_SNAPSHOTS
    if (snapshot_index_ == index) {
      voters.list_peers(&restored_voters_);
    }
#endif
    ready_.notify_all();
  }

  void on_leader_start(int64_t term) override {
    std::scoped_lock lock(mutex_);
    assert(!following_);
    term_ = term;
    ready_.notify_all();
  }

  void on_start_following(const braft::LeaderChangeContext& context) override {
    std::scoped_lock lock(mutex_);
    assert(!following_ && context.term() > 0);
    following_ = context.leader_id();
    following_term_ = context.term();
  }

  void on_stop_following(const braft::LeaderChangeContext& context) override {
    std::scoped_lock lock(mutex_);
    assert(following_ == context.leader_id() && following_term_ == context.term());
    following_.reset();
  }

  void on_shutdown() override {
    std::scoped_lock lock(mutex_);
    assert(!following_);
    ++closed;
  }

#ifdef QUORUMKIT_BRAFT_CPP_SNAPSHOTS
  void on_snapshot_save(braft::SnapshotWriter* writer, braft::Closure* done) override {
    if (fail_snapshot.exchange(false)) {
      done->status().set_error(EIO, "Capture failed");
      done->Run();
      return;
    }

    const auto path = std::filesystem::path(writer->get_path()) / "state";
    std::ofstream file(path);
    {
      std::scoped_lock lock(mutex_);
      for (const auto& text : data_) {
        file << text << '\n';
      }
    }

    file.close();
    assert(file);
    braft::LocalFileMeta metadata;
    metadata.set_user_meta("schema=1");
    metadata.set_checksum("test-checksum");
    assert(writer->add_file("state", &metadata) == 0);
    assert(writer->add_file("state", &metadata) != 0);
    snapshot_completion_ = std::jthread([done] { done->Run(); });
  }

  int on_snapshot_load(braft::SnapshotReader* reader) override {
    if (on_restore) {
      on_restore();
    }

    braft::SnapshotMeta snapshot;
    assert(reader->load_meta(&snapshot) == 0 && snapshot.last_included_index() > 0 && snapshot.peers_size() == 1);
    braft::LocalFileMeta metadata;
    assert(reader->get_file_meta("state", &metadata) == 0 && metadata.user_meta() == "schema=1" &&
           metadata.checksum() == "test-checksum");

    std::ifstream file(std::filesystem::path(reader->get_path()) / "state");
    assert(file);
    std::scoped_lock lock(mutex_);
    data_.clear();
    for (std::string line; std::getline(file, line);) {
      data_.push_back(line);
    }

    snapshot_index_ = snapshot.last_included_index();
    ++restores;
    return file.eof() && !fail_restore ? 0 : EIO;
  }

  std::vector<braft::PeerId> RestoredVoters() {
    std::scoped_lock lock(mutex_);
    return restored_voters_;
  }

  std::function<void()> on_restore;
  std::atomic<int> restores = 0;
  std::atomic<bool> fail_snapshot = false;
  bool fail_restore = false;
#endif

  void on_error(const braft::Error& error) override { failed_.set_value({error.type(), error.status().error_code()}); }

  void WaitForFailure(braft::ErrorType type = braft::ERROR_TYPE_STATE_MACHINE, int error = braft::ESTATEMACHINE) {
    auto future = failed_.get_future();
    assert(future.wait_for(kWait) == std::future_status::ready);
    const auto [actual_type, actual_error] = future.get();
    assert(actual_type == type && actual_error == error);
  }

  int64_t WaitForLeader() {
    std::unique_lock lock(mutex_);
    assert(ready_.wait_for(lock, kWait, [&] { return term_ > 0; }));
    return term_;
  }

  void WaitForDataAndVoters(const std::vector<std::string>& expected, std::size_t voters) {
    std::unique_lock lock(mutex_);
    assert(ready_.wait_for(lock, kWait, [&] { return data_.size() >= expected.size() && voters_ == voters; }));
    assert(data_ == expected);
  }

  braft::PeerId LeaderAtApply(const std::string& data) {
    std::scoped_lock lock(mutex_);
    return leaders_at_apply_.at(data);
  }

  int closed = 0;
  std::function<void(int64_t)> applying;

 private:
  std::mutex mutex_;
  std::condition_variable ready_;
  std::vector<std::string> data_;
  std::map<std::string, braft::PeerId> leaders_at_apply_;
  std::optional<braft::PeerId> following_;
  int64_t following_term_ = 0;
  std::size_t voters_ = 0;
  int64_t term_ = 0;
  std::promise<std::pair<braft::ErrorType, int>> failed_;
#ifdef QUORUMKIT_BRAFT_CPP_SNAPSHOTS
  std::jthread snapshot_completion_;
  int64_t snapshot_index_ = 0;
  std::vector<braft::PeerId> restored_voters_;
#endif
};

int Submit(braft::Node& node, const char* bytes, int64_t term = -1) {
  butil::IOBuf data;
  assert(data.append(bytes) == 0);

  Done done;
  braft::Task task;
  task.data = &data;
  task.done = &done;
  task.expected_term = term;
  node.apply(task);
  assert(data.empty());
  return done.Result();
}

template <typename Peer>
void ParseConfiguration() {
  const auto first = Peer("127.0.0.1:5001:0");
  const auto second = Peer("127.0.0.1:5002:7");
  braft::Configuration voters;
  assert(voters.parse_from("127.0.0.1:5002:7:0,,127.0.0.1:5001,127.0.0.1:5002:7") == 0);
  assert(voters.equals(std::vector<braft::PeerId>{first, second}));
  std::ostringstream text;
  text << voters;
  assert(text.str() == first.to_string() + "," + second.to_string());

  assert(voters.parse_from("127.0.0.1:5001:0,127.0.0.1:65536:0") == -1);
  assert(voters.equals(std::vector<braft::PeerId>{first}));
  assert(voters.parse_from("127.0.0.1:5001:2147483648") == -1 && voters.empty());
  assert(voters.parse_from("") == 0 && voters.empty());

  if constexpr (requires(Peer peer) { peer.role; }) {
    assert(voters.parse_from("127.0.0.1:5001:4:1") == 0);
    assert(voters.begin()->to_string() == "127.0.0.1:5001:4:1");
  } else {
    assert(voters.parse_from("127.0.0.1:5001:4:1") == -1);
  }
}

void ExpireCatchupForOfflinePeer() {
  DataDirectory directory;
  Server local;
  Server offline;
  App app;
  braft::Node node("catchup", local.peer());
  auto options = directory.Options(app);
  options.initial_conf.add_peer(local.peer());
  assert(node.init(options) == 0);
  app.WaitForLeader();

  Done add;
  node.add_peer(offline.peer(), &add);
  assert(add.Result() == ETIMEDOUT);
  std::vector<braft::PeerId> voters;
  assert(node.list_peers(&voters).ok() && options.initial_conf.equals(voters));
  assert(Submit(node, "after timeout") == 0);
  node.shutdown(nullptr);
  node.join();
}

void ChangeAndTransfer() {
  DataDirectory first_dir;
  DataDirectory second_dir;
  Server first_server;
  Server second_server;
  App first;
  App second;
  braft::Node leader("nodes", first_server.peer());
  braft::Node learner("nodes", second_server.peer());
  auto options = first_dir.Options(first);
  options.initial_conf.add_peer(first_server.peer());
  assert(leader.init(options) == 0);
  assert(learner.init(second_dir.Options(second)) == 0);

  const auto term = first.WaitForLeader();
  assert(leader.is_leader() && leader.leader_id() == first_server.peer() && !leader.is_leader_lease_valid());
  const auto timing_budget = options.election_timeout_ms + options.max_clock_drift_ms;
  assert(leader.reset_election_timeout_ms(timing_budget + 1).error_code() == EINVAL);
  assert(leader.reset_election_timeout_ms(745).ok());
  leader.reset_election_timeout_ms(600, 0);
  assert(leader.reset_election_timeout_ms(601).error_code() == EINVAL);
  assert(leader.reset_election_timeout_ms(599).ok());

  assert(Submit(leader, "stale", term + 1) == EPERM);
  assert(Submit(leader, "first") == 0);

  braft::UserLog log;
  assert(leader.read_committed_user_log(1, &log).ok() && log.log_data().to_string() == "first");
  assert(leader.read_committed_user_log(log.log_index() + 1, &log).error_code() == braft::ENOMOREUSERLOG);

  Done change;
  leader.change_peers(options.initial_conf, &change);
  assert(change.Result() == 0);

  const auto before_add = butil::monotonic_time_ms();
  Done add;
  leader.add_peer(second_server.peer(), &add);
  assert(add.Result() == 0);
  braft::NodeStatus status;
  leader.get_status(nullptr);
  leader.get_status(&status);
  assert(status.unstable_followers.empty() && status.stable_followers.size() == 1);
  const auto& replication = status.stable_followers.at(second_server.peer());
  assert(replication.valid && !replication.installing_snapshot);
  assert(replication.next_index == status.last_index + 1);
  assert(replication.last_rpc_send_timestamp >= before_add);
  assert(replication.last_rpc_send_timestamp <= butil::monotonic_time_ms());
  learner.get_status(&status);
  assert(status.stable_followers.empty() && status.unstable_followers.empty());

  auto voters = options.initial_conf;
  voters.add_peer(second_server.peer());
  std::vector<braft::PeerId> listed;
  assert(leader.list_peers(&listed).ok() && voters.equals(listed));
  assert(leader.reset_peers(options.initial_conf).error_code() == ENOTSUP);
  assert(leader.list_peers(&listed).ok() && voters.equals(listed));
  second.WaitForDataAndVoters({"first"}, 2);
  assert(second.LeaderAtApply("first") == first_server.peer());

  assert(leader.transfer_leadership_to(second_server.peer()) == 0);
  assert(second.WaitForLeader() > term);
  assert(Submit(learner, "second") == 0);
  first.WaitForDataAndVoters({"first", "second"}, 2);
  assert(first.LeaderAtApply("second") == second_server.peer());
  second.WaitForDataAndVoters({"first", "second"}, 2);

  learner.enter_readonly_mode();
  Done remove;
  learner.remove_peer(first_server.peer(), &remove);
  assert(remove.Result() == 0);
  assert(learner.list_peers(&listed).ok() && listed == std::vector{second_server.peer()});

  Done remove_last;
  learner.remove_peer(second_server.peer(), &remove_last);
  assert(remove_last.Result() == EINVAL);
  assert(learner.readonly());
  learner.leave_readonly_mode();
  assert(Submit(learner, "third") == 0);
  second.WaitForDataAndVoters({"first", "second", "third"}, 1);

  Done first_stop;
  Done second_stop;
  leader.shutdown(&first_stop);
  leader.shutdown(&second_stop);
  learner.shutdown(nullptr);
  leader.join();
  learner.join();
  assert(first_stop.Result() == 0 && second_stop.Result() == 0);
  assert(first.closed == 1 && second.closed == 1);
}

#ifdef QUORUMKIT_BRAFT_GC
void RemoveLocalData() {
  DataDirectory directory;
  Server server;
  App app;
  braft::Node node("remove", server.peer());
  auto options = directory.Options(app);
  options.initial_conf.add_peer(server.peer());
  assert(node.init(options) == 0);
  app.WaitForLeader();
  assert(Submit(node, "last write") == 0);

  const braft::GCOptions gc{.vgid = "remove_7",
                            .log_uri = options.log_uri,
                            .raft_meta_uri = options.raft_meta_uri,
                            .snapshot_uri = options.snapshot_uri};
  assert(braft::gc_raft_data(gc) == -1 && errno == EWOULDBLOCK);
  assert(Submit(node, "still open") == 0);
  node.shutdown(nullptr);
  node.join();

  auto invalid = gc;
  invalid.raft_meta_uri = options.log_uri + "/nested";
  assert(braft::gc_raft_data(invalid) == -1 && errno == EINVAL);
  assert(std::filesystem::exists(directory.Path() / "log"));

  const auto linked = directory.Path() / "linked";
  std::filesystem::create_directory_symlink(directory.Path() / "raft_meta", linked);
  invalid.raft_meta_uri = "local://" + linked.string();
  assert(braft::gc_raft_data(invalid) == -1);
  assert(std::filesystem::is_symlink(linked));

  const auto leveldb_marker = directory.Path() / "raft_meta" / "CURRENT";
  std::ofstream(leveldb_marker).close();
  assert(braft::gc_raft_data(gc) == -1 && errno == EINVAL);
  assert(std::filesystem::is_regular_file(leveldb_marker));
  std::filesystem::remove(leveldb_marker);

  assert(braft::gc_raft_data(gc) == 0);
  assert(!std::filesystem::exists(directory.Path() / "log"));
  assert(!std::filesystem::exists(directory.Path() / "raft_meta"));
  assert(braft::gc_raft_data(gc) == 0);
}
#endif

void StopOnApplyFailure() {
  DataDirectory directory;
  Server server;
  App app;
  braft::Node node("failure", server.peer());
  auto options = directory.Options(app);
  options.initial_conf.add_peer(server.peer());
  assert(node.init(options) == 0);
  (void)app.WaitForLeader();
  assert(Submit(node, "fail") == braft::ESTATEMACHINE);
  app.WaitForFailure();

  braft::NodeStatus status;
  node.get_status(&status);
  assert(status.state == braft::STATE_ERROR);
}

void ReportApplyingIndex() {
  DataDirectory directory;
  Server server;
  std::promise<int64_t> applying;
  std::promise<void> release;
  auto started = applying.get_future();
  auto resume = release.get_future();
  App app;
  app.applying = [&](int64_t index) {
    applying.set_value(index);
    assert(resume.wait_for(kWait) == std::future_status::ready);
  };

  braft::Node node("applying", server.peer());
  auto options = directory.Options(app);
  options.initial_conf.add_peer(server.peer());
  assert(node.init(options) == 0);
  auto result = std::async(std::launch::async, [&] { return Submit(node, "value", app.WaitForLeader()); });
  assert(started.wait_for(kWait) == std::future_status::ready);
  const auto index = started.get();

  braft::NodeStatus status;
  node.get_status(&status);
  assert(index > 0 && status.applying_index == index);
  assert(status.known_applied_index < index);
  assert(status.committed_index >= index && status.disk_index >= index);
  assert(status.pending_queue_size == 0);

  release.set_value();
  assert(result.wait_for(kWait) == std::future_status::ready && result.get() == 0);
  const auto deadline = std::chrono::steady_clock::now() + kWait;
  do {
    node.get_status(&status);
    if (status.known_applied_index >= index) {
      assert(status.applying_index == 0);
      return;
    }

    std::this_thread::sleep_for(1ms);
  } while (std::chrono::steady_clock::now() < deadline);
  assert(false && "The applied index did not advance");
}

void CheckElectionFlags() {
  using quorumkit::braft::ResolveElectionTiming;
  const auto timing = ResolveElectionTiming(800, 4, 60);
  assert(timing && timing->heartbeat_ms == 200 && timing->jitter_ms == 60);
  assert(ResolveElectionTiming(3)->heartbeat_ms == 2);

  GFLAGS_NAMESPACE::FlagSaver flags;
  assert(!GFLAGS_NAMESPACE::SetCommandLineOption("raft_election_heartbeat_factor", "1").empty());
  DataDirectory directory;
  Server server;
  App app;
  braft::Node node("timing", server.peer());
  auto options = directory.Options(app);
  options.initial_conf.add_peer(server.peer());
  assert(node.init(options) == EINVAL);
  assert(!GFLAGS_NAMESPACE::SetCommandLineOption("raft_election_heartbeat_factor", "4").empty());
  assert(!GFLAGS_NAMESPACE::SetCommandLineOption("raft_max_election_delay_ms", "60").empty());
  assert(node.init(options) == 0);
  (void)app.WaitForLeader();
  assert(node.reset_election_timeout_ms(250).ok());
  assert(Submit(node, "timed write") == 0);
}

void CheckLogFlags() {
  GFLAGS_NAMESPACE::FlagSaver flags;
  DataDirectory directory;
  Server server;
  App app;
  braft::Node node("limits", server.peer());
  auto options = directory.Options(app);
  options.initial_conf.add_peer(server.peer());

  assert(!GFLAGS_NAMESPACE::SetCommandLineOption("raft_max_segment_size", "0").empty());
  assert(node.init(options) == EINVAL);
  assert(!GFLAGS_NAMESPACE::SetCommandLineOption("raft_max_segment_size", "24").empty());
  assert(!GFLAGS_NAMESPACE::SetCommandLineOption("raft_max_entries_size", "0").empty());
  assert(node.init(options) == EINVAL);
  assert(!GFLAGS_NAMESPACE::SetCommandLineOption("raft_max_entries_size", "1").empty());
  assert(!GFLAGS_NAMESPACE::SetCommandLineOption("raft_max_parallel_append_entries_rpc_num", "0").empty());
  assert(node.init(options) == EINVAL);
  assert(std::filesystem::is_empty(directory.Path()));

  assert(!GFLAGS_NAMESPACE::SetCommandLineOption("raft_max_parallel_append_entries_rpc_num", "2").empty());
  assert(node.init(options) == 0);
  app.WaitForLeader();
  assert(Submit(node, "rotate") == 0);
  assert(std::filesystem::is_regular_file(directory.Path() / "log" / "log_00000000000000000001_00000000000000000001"));
  node.shutdown(nullptr);
  node.join();
}

template <typename Options, typename Peer>
void RejectWitness() {
  if constexpr (requires(Options options, Peer peer) {
                  options.witness;
                  peer.role;
                }) {
    DataDirectory directory;
    Server server;
    App app;
    Options options = directory.Options(app);
    options.initial_conf.add_peer(server.peer());

    braft::Node node("replica", server.peer());
    options.witness = true;
    assert(node.init(options) == ENOTSUP);

    Peer witness = server.peer();
    witness.role = static_cast<decltype(witness.role)>(1);
    braft::Node witness_node("witness", witness);
    options.witness = false;
    assert(witness_node.init(options) == ENOTSUP);
    assert(std::filesystem::is_empty(directory.Path()));
    assert(app.closed == 0);
  }
}

void RejectLeaderLease() {
  GFLAGS_NAMESPACE::FlagSaver flags;
  assert(!GFLAGS_NAMESPACE::SetCommandLineOption("raft_enable_leader_lease", "true").empty());

  DataDirectory directory;
  Server server;
  App app;
  braft::Node node("lease", server.peer());
  auto options = directory.Options(app);
  options.initial_conf.add_peer(server.peer());
  assert(node.init(options) == ENOTSUP);
  assert(std::filesystem::is_empty(directory.Path()));
  assert(app.closed == 0);

  assert(!GFLAGS_NAMESPACE::SetCommandLineOption("raft_enable_leader_lease", "false").empty());
  assert(node.init(options) == 0);
  (void)app.WaitForLeader();
  braft::LeaderLeaseStatus lease;
  node.get_leader_lease_status(&lease);
  assert(lease.state == braft::LEASE_DISABLED && !node.is_leader_lease_valid());
}

void RequestElection() {
  DataDirectory directory;
  butil::fd_guard occupied;
  int first_port = 0;
  Server server([&](butil::EndPoint address) {
    first_port = address.port;
    occupied.reset(butil::tcp_listen(address));
    assert(occupied >= 0);
  });
  assert(first_port > 0 && server.peer().addr.port != first_port);

  App app;
  braft::Node node("election", server.peer());
  auto options = directory.Options(app);
  options.initial_conf.add_peer(server.peer());
  options.election_timeout_ms = 30000;
  assert(node.init(options) == 0);
  assert(node.vote(options.election_timeout_ms + options.max_clock_drift_ms + 1).error_code() == EINVAL);

  assert(node.vote(100).ok());
  (void)app.WaitForLeader();
  assert(node.vote(100).error_code() == EPERM);
  assert(Submit(node, "elected") == 0);
}

class PreparingApp final : public App, public quorumkit::braft::NodeStartup {
 public:
  explicit PreparingApp(const std::filesystem::path& root) : root_(root) {}

  std::error_code PrepareApplication() override {
    ++preparations;
    CheckStoreLocked();
    return fail ? std::make_error_code(std::errc::io_error) : std::error_code{};
  }

  void on_shutdown() override {
    CheckStoreLocked();
    App::on_shutdown();
  }

  int preparations = 0;
  bool fail = true;

 private:
  void CheckStoreLocked() const {
    const butil::fd_guard directory(open(root_.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    assert(directory >= 0 && flock(directory, LOCK_EX | LOCK_NB) == -1 && errno == EWOULDBLOCK);
  }

  std::filesystem::path root_;
};

void PrepareAndShutdownWithTheStoreLocked() {
  DataDirectory directory;
  Server server;
  PreparingApp app(directory.Path());
  auto options = directory.Options(app);
  options.initial_conf.add_peer(server.peer());
  {
    const butil::fd_guard lock(open(directory.Path().c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    assert(lock >= 0 && flock(lock, LOCK_EX | LOCK_NB) == 0);
    braft::Node node("prepare", server.peer());
    assert(node.init(options) == EWOULDBLOCK && app.preparations == 0);
  }

  {
    braft::Node node("prepare", server.peer());
    assert(node.init(options) == EIO && app.preparations == 1);
  }

  app.fail = false;
  braft::Node node("prepare", server.peer());
  assert(node.init(options) == 0 && app.preparations == 2);
  (void)app.WaitForLeader();
  assert(Submit(node, "prepared") == 0);

  Done stopped;
  node.shutdown(&stopped);
  assert(stopped.Result() == 0);
  node.join();
  assert(app.closed == 1);

  const butil::fd_guard lock(open(directory.Path().c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
  assert(lock >= 0 && flock(lock, LOCK_EX | LOCK_NB) == 0);
}

void OpenSeparateLocalStores() {
  DataDirectory log_store;
  DataDirectory meta_store;
  Server server;
  const auto records = log_store.Path() / "records";
  const auto terms = meta_store.Path() / "term-and-vote";
  std::filesystem::create_directory(records);
  std::filesystem::create_directory(terms);

  const auto make_options = [&](App& app) {
    auto options = log_store.Options(app);
    options.log_uri = "local://" + records.string() + "/";
    options.raft_meta_uri = "local://" + terms.string();
    options.initial_conf.add_peer(server.peer());
    return options;
  };

  {
    App app;
    braft::Node node("separate", server.peer());
    assert(node.init(make_options(app)) == 0);
    (void)app.WaitForLeader();
    node.enter_readonly_mode();
    braft::NodeStatus status;
    node.get_status(&status);
    assert(status.readonly && node.readonly());
    assert(Submit(node, "read-only") == braft::EREADONLY);
    node.leave_readonly_mode();
    assert(!node.readonly());
    assert(Submit(node, "durable") == 0);

    Done saved;
    node.snapshot(&saved);
    assert(saved.Result() == ENOTSUP);

    DataDirectory other;
    App duplicate_app;
    auto duplicate = make_options(duplicate_app);
    duplicate.log_uri = "local://" + other.Path().string();
    braft::Node duplicate_node("other", server.peer());
    assert(duplicate_node.init(duplicate) == EWOULDBLOCK);
    assert(std::filesystem::is_empty(other.Path()));
  }

  App app;
  braft::Node node("separate", server.peer());
  assert(node.init(make_options(app)) == 0);
  (void)app.WaitForLeader();
  braft::UserLog log;
  assert(node.read_committed_user_log(1, &log).ok());
  assert(log.log_data().to_string() == "durable");
}

struct MetaDisk {
  int64_t term = 1;
  braft::PeerId vote;
  std::string_view key = "custom-meta_7";
  bool fail_load = false;
  bool fail_save = false;
  bool fail_remove = false;
  unsigned opens = 0;
  unsigned closes = 0;
  unsigned removals = 0;
};

class TestMetaStorage final : public braft::RaftMetaStorage {
 public:
  explicit TestMetaStorage(MetaDisk& disk) : disk_(disk) {}
  ~TestMetaStorage() override { ++disk_.closes; }

  butil::Status init() override { return {}; }

  butil::Status set_term_and_votedfor(int64_t term, const braft::PeerId& peer,
                                      const braft::VersionedGroupId& key) override {
    assert(key == disk_.key);
    if (disk_.fail_save) {
      return {EIO, "Could not sync term and vote"};
    }

    disk_.term = term;
    disk_.vote = peer;
    return {};
  }

  butil::Status get_term_and_votedfor(int64_t* term, braft::PeerId* peer, const braft::VersionedGroupId& key) override {
    assert(key == disk_.key);
    if (disk_.fail_load) {
      return {EIO, "Could not read term and vote"};
    }

    *term = disk_.term;
    *peer = disk_.vote;
    return {};
  }

  braft::RaftMetaStorage* new_instance(const std::string& parameter) const override {
    if (parameter != "test-metadata") {
      return nullptr;
    }

    ++disk_.opens;
    return new TestMetaStorage(disk_);
  }

  butil::Status gc_instance(const std::string& parameter, const braft::VersionedGroupId& key) const override {
    assert(parameter == "test-metadata" && key == disk_.key && disk_.opens == disk_.closes);
    ++disk_.removals;
    if (disk_.fail_remove) {
      return {EIO, "Could not remove term and vote"};
    }

    disk_.term = 1;
    disk_.vote = {};
    return {};
  }

 private:
  MetaDisk& disk_;
};

void CreateLocalMetadata() {
  DataDirectory data;
  const auto path = data.Path() / "metadata";
  const auto uri = "local://" + path.string();
  const braft::PeerId peer("127.0.0.1:8200:7");
  std::unique_ptr<braft::RaftMetaStorage> store(braft::RaftMetaStorage::create(uri));
  assert(store && !std::filesystem::exists(path));

  int64_t term = 0;
  braft::PeerId voted_for;
  assert(store->get_term_and_votedfor(&term, &voted_for, "group_0").error_code() == EINVAL);
  assert(store->init().ok());
  assert(store->init().ok());
  assert(store->get_term_and_votedfor(&term, &voted_for, "group_0").ok());
  assert(term == 1 && voted_for.is_empty());
  assert(store->set_term_and_votedfor(8, peer, "group_0").ok());
  assert(store->get_term_and_votedfor(&term, &voted_for, "group_7").ok());
  assert(term == 8 && voted_for == peer);

  quorumkit::braft::HardState disk;
  assert(!quorumkit::braft::LoadHardState(path, disk));
  assert(disk.term == 8 && disk.voted_for == peer.to_string());

  std::unique_ptr<braft::RaftMetaStorage> reopened(store->new_instance(path.string()));
  assert(reopened && !reopened->init().ok());
  assert(!braft::RaftMetaStorage::destroy(uri, "group_0").ok());
  store.reset();

  assert(reopened->init().ok());
  assert(reopened->get_term_and_votedfor(&term, &voted_for, "group_0").ok());
  assert(term == 8 && voted_for == peer);

  const auto blocked = path / "raft_meta.quorumkit.tmp";
  assert(std::filesystem::create_directory(blocked));
  assert(!reopened->set_term_and_votedfor(9, {}, "group_0").ok());
  assert(!reopened->get_term_and_votedfor(&term, &voted_for, "group_0").ok());
  assert(!reopened->init().ok());
  reopened.reset();
  assert(std::filesystem::remove(blocked));

  reopened.reset(braft::RaftMetaStorage::create(uri));
  assert(reopened && reopened->init().ok());
  assert(reopened->get_term_and_votedfor(&term, &voted_for, "group_0").ok());
  assert(term == 8 && voted_for == peer);
  assert(reopened->set_term_and_votedfor(9, {}, "group_0").ok());
  assert(!quorumkit::braft::LoadHardState(path, disk));
  assert(disk.term == 9 && !disk.voted_for);
  reopened.reset();

  std::ofstream(path / "CURRENT") << "MANIFEST-000001\n";
  assert(!braft::RaftMetaStorage::destroy(uri, "group_0").ok());
  assert(std::filesystem::exists(path / "CURRENT"));
  assert(std::filesystem::remove(path / "CURRENT"));
  assert(braft::RaftMetaStorage::destroy(uri, "group_0").ok());
  assert(!std::filesystem::exists(path));
  assert(braft::RaftMetaStorage::destroy(uri, "group_0").ok());
  assert(!braft::RaftMetaStorage::create("local://"));
}

void CreateRegisteredMetadata() {
  static MetaDisk disk;
  static const TestMetaStorage extension(disk);
  braft::meta_storage_extension()->RegisterOrDie("factory-meta", &extension);

  const std::string uri = " factory-meta ://test- metadata";
  std::unique_ptr<braft::RaftMetaStorage> store(braft::RaftMetaStorage::create(uri));
  assert(store && disk.opens == 1 && disk.closes == 0);
  assert(store->init().ok());
  assert(store->set_term_and_votedfor(6, {}, "custom-meta_7").ok());
  store.reset();
  assert(disk.closes == 1);

  disk.fail_remove = true;
  assert(braft::RaftMetaStorage::destroy(uri, "custom-meta_7").error_code() == EIO);
  assert(disk.term == 6 && disk.removals == 1);
  disk.fail_remove = false;
  assert(braft::RaftMetaStorage::destroy(uri, "custom-meta_7").ok());
  assert(disk.term == 1 && disk.removals == 2);

  assert(!braft::RaftMetaStorage::create("factory-meta://rejected"));
  assert(!braft::RaftMetaStorage::create("no-such-meta://disk"));
  assert(braft::RaftMetaStorage::destroy("no-such-meta://disk", "custom-meta_7").error_code() == EINVAL);
}

struct SnapshotDisk {
  bool fail_remove = true;
  int removals = 0;
};

#if defined(QUORUMKIT_BRAFT_SNAPSHOT_META_TABLE) && defined(QUORUMKIT_BRAFT_FILE_SYSTEM)
class SnapshotFileSystem final : public braft::PosixFileSystemAdaptor {
 public:
  explicit SnapshotFileSystem(bool fail_sync) : fail_sync_(fail_sync) {}

  braft::FileAdaptor* open(const std::string& path, int flags, const google::protobuf::Message* meta,
                           butil::File::Error* error) override {
    assert(std::filesystem::path(path).filename() == "state");
    const auto* file = dynamic_cast<const braft::LocalFileMeta*>(meta);
    assert(file && file->user_meta() == "schema=1" && file->checksum() == "test-checksum");
    assert(file->source() == braft::FILE_SOURCE_LOCAL);
    if ((flags & O_ACCMODE) == O_RDONLY) {
      ++read_opens;
    } else {
      assert((flags & O_ACCMODE) == O_WRONLY);
      ++opens;
    }

    auto* opened = PosixFileSystemAdaptor::open(path, flags, meta, error);
    return opened ? new TestFile(*this, opened, *file) : nullptr;
  }

  bool open_snapshot(const std::string&) override {
    ++images_opened;
    return true;
  }

  void close_snapshot(const std::string&) override { ++images_closed; }

  std::atomic<int> read_opens = 0;
  std::atomic<int> reads = 0;
  std::atomic<int> images_opened = 0;
  std::atomic<int> images_closed = 0;
  std::atomic<int> opens = 0;
  std::atomic<int> syncs = 0;
  std::atomic<int> closes = 0;

 private:
  class TestFile final : public braft::FileAdaptor {
   public:
    TestFile(SnapshotFileSystem& fs, braft::FileAdaptor* file, const braft::LocalFileMeta& meta)
        : fs_(fs), file_(file), meta_(meta) {}

    ssize_t write(const butil::IOBuf& data, off_t offset) override { return file_->write(data, offset); }

    ssize_t read(butil::IOPortal* output, off_t offset, size_t size) override {
      assert(meta_.user_meta() == "schema=1" && meta_.checksum() == "test-checksum");
      ++fs_.reads;
      return file_->read(output, offset, size);
    }

    ssize_t size() override { return std::numeric_limits<ssize_t>::max(); }

    bool sync() override {
      ++fs_.syncs;
      return !fs_.fail_sync_ && file_->sync();
    }

    bool close() override {
      assert(meta_.user_meta() == "schema=1" && meta_.checksum() == "test-checksum");
      ++fs_.closes;
      return file_->close();
    }

   private:
    SnapshotFileSystem& fs_;
    std::unique_ptr<braft::FileAdaptor> file_;
    const braft::LocalFileMeta& meta_;
  };

  bool fail_sync_;
};

class SnapshotStorageWithFileSystem final : public braft::LocalSnapshotStorage {
 public:
  using LocalSnapshotStorage::LocalSnapshotStorage;

  int set_file_system_adaptor(braft::FileSystemAdaptor* fs) override {
    assert(!fs_ && dynamic_cast<SnapshotFileSystem*>(fs));
    fs_ = fs;
    return 0;
  }

  int set_snapshot_throttle(braft::SnapshotThrottle* throttle) override {
    assert(!has_throttle_ && throttle);
    has_throttle_ = true;
    return LocalSnapshotStorage::set_snapshot_throttle(throttle);
  }

  int init() override {
    assert(fs_ && has_throttle_);
    return LocalSnapshotStorage::init();
  }

 private:
  scoped_refptr<braft::FileSystemAdaptor> fs_;
  bool has_throttle_ = false;
};
#endif

class TestSnapshotStorage final : public braft::SnapshotStorage {
 public:
  explicit TestSnapshotStorage(SnapshotDisk& disk) : disk_(disk) {}

  int init() override {
    if (initialized_) {
      return EALREADY;
    }

    initialized_ = true;
    return 0;
  }

  braft::SnapshotWriter* create() override { return nullptr; }
  int close(braft::SnapshotWriter*) override { return ENOTSUP; }
  braft::SnapshotReader* open() override { return nullptr; }
  int close(braft::SnapshotReader*) override { return ENOTSUP; }
  braft::SnapshotReader* copy_from(const std::string&) override { return nullptr; }
  braft::SnapshotCopier* start_to_copy_from(const std::string&) override { return nullptr; }
  int close(braft::SnapshotCopier*) override { return ENOTSUP; }

  braft::SnapshotStorage* new_instance(const std::string& parameter) const override {
#if defined(QUORUMKIT_BRAFT_SNAPSHOT_META_TABLE) && defined(QUORUMKIT_BRAFT_FILE_SYSTEM)
    if (parameter.starts_with("fs|")) {
      return new SnapshotStorageWithFileSystem(parameter.substr(3));
    }
#endif
#ifdef QUORUMKIT_BRAFT_SNAPSHOT_META_TABLE
    const auto sep = parameter.find('|');
    if (sep != std::string::npos) {
      butil::EndPoint address;
      assert(butil::str2endpoint(parameter.substr(0, sep).c_str(), &address) == 0);
      auto* local = new braft::LocalSnapshotStorage(parameter.substr(sep + 1));
      local->set_server_addr(address);
      return local;
    }
#endif
#ifdef QUORUMKIT_BRAFT_CPP_SNAPSHOTS
    if (parameter.starts_with('/')) {
      return braft::SnapshotStorage::create("local://" + parameter);
    }
#endif
    return parameter == "test-snapshot" ? new TestSnapshotStorage(disk_) : nullptr;
  }

  butil::Status gc_instance(const std::string& parameter) const override {
    assert(parameter == "test-snapshot");
    ++disk_.removals;
    return disk_.fail_remove ? butil::Status(EIO, "Could not remove snapshot") : butil::Status{};
  }

 private:
  SnapshotDisk& disk_;
  bool initialized_ = false;
};

#ifdef QUORUMKIT_BRAFT_CPP_SNAPSHOTS
class TestThrottle final : public braft::SnapshotThrottle {
 public:
  explicit TestThrottle(bool sender, int64_t retry_ms = 5) : sender_(sender), retry_ms_(retry_ms) {}

  size_t throttled_by_throughput(int64_t bytes) override {
    return ++reservations == 1 ? 0 : static_cast<size_t>(std::min<int64_t>(bytes, 13));
  }

  bool add_one_more_task(bool sender) override {
    assert(sender == sender_);
    if (++attempts == 1) {
      return false;
    }

    ++active;
    return true;
  }

  void finish_one_task(bool sender) override { assert(sender == sender_ && active.fetch_sub(1) > 0); }

  int64_t get_retry_interval_ms() override { return retry_ms_; }

  std::atomic<int> attempts = 0;
  std::atomic<int> active = 0;
  std::atomic<int> reservations = 0;

 private:
  bool sender_;
  int64_t retry_ms_;
};

void CreateLocalSnapshots() {
  DataDirectory data;
  const auto path = data.Path() / "snapshot";
  const auto uri = "local://" + path.string();
  const auto create = [&] { return std::unique_ptr<braft::SnapshotStorage>(braft::SnapshotStorage::create(uri)); };
  auto store = create();
  assert(store && !std::filesystem::exists(path));
  assert(store->init() == 0);
  assert(!store->open() && errno == ENODATA);

  const auto write = [](braft::SnapshotStorage& storage, int64_t index, std::string_view payload) {
    auto* writer = storage.create();
    assert(writer);
#ifdef QUORUMKIT_BRAFT_SNAPSHOT_META_TABLE
    auto* local = dynamic_cast<braft::LocalSnapshotWriter*>(writer);
    assert(local && local->init() == 0 && local->snapshot_index() == 0);
    assert(local->file_system() == braft::default_file_system());
#endif

    const auto directory = std::filesystem::path(writer->get_path());
    std::filesystem::create_directory(directory / "nested");
    std::ofstream(directory / "nested/state") << payload;

    braft::LocalFileMeta file;
    file.set_checksum("checksum");
    file.set_user_meta("application meta");
    for (const auto* name : {"", "nested//state", "nested/./state", "nested/", "__raft_snapshot_meta",
                             "__raft_snapshot_meta.tmp", "__raft_snapshot_meta.quorumkit.tmp"}) {
      assert(writer->add_file(name, &file) != 0);
    }
    assert(writer->add_file(std::string("state\0copy", 10), &file) != 0);

    assert(writer->add_file("nested/state", &file) == 0);
    assert(writer->add_file("nested/state", &file) != 0);

    braft::SnapshotMeta meta;
    meta.set_last_included_index(index);
    meta.set_last_included_term(2);
    meta.add_peers("127.0.0.1:8500:7");
    meta.add_old_peers("127.0.0.1:8501:7");
    assert(writer->save_meta(meta) == 0);
#ifdef QUORUMKIT_BRAFT_SNAPSHOT_META_TABLE
    assert(local->snapshot_index() == index && local->sync() == 0);
    braft::LocalSnapshotMetaTable saved;
    assert(saved.load_from_file(local->file_system(), (directory / "__raft_snapshot_meta").string()) == 0);
    assert(saved.has_meta() && saved.meta().last_included_index() == index);
    assert(saved.get_file_meta("nested/state", &file) == 0 && file.user_meta() == "application meta");
    assert(writer->remove_file("nested/state") == 0 && writer->get_file_meta("nested/state", nullptr) != 0);
    assert(writer->add_file("nested/state", &file) == 0);
#endif

    assert(storage.close(writer) == 0);
  };

  const auto read = [](braft::SnapshotReader& reader, int64_t index, std::string_view expected) {
#ifdef QUORUMKIT_BRAFT_SNAPSHOT_META_TABLE
    auto* local = dynamic_cast<braft::LocalSnapshotReader*>(&reader);
    assert(local && local->init() == 0 && local->snapshot_index() == index);
#endif

    braft::SnapshotMeta meta;
    assert(reader.load_meta(&meta) == 0 && meta.last_included_index() == index && meta.last_included_term() == 2);
    assert(meta.peers_size() == 1 && meta.peers(0) == "127.0.0.1:8500:7");
    assert(meta.old_peers_size() == 1 && meta.old_peers(0) == "127.0.0.1:8501:7");
    std::vector<std::string> files;
    reader.list_files(&files);
    assert(files == std::vector<std::string>{"nested/state"});

    braft::LocalFileMeta payload;
    assert(reader.get_file_meta(files.front(), &payload) == 0);
    assert(payload.checksum() == "checksum" && payload.user_meta() == "application meta");
    std::string bytes;
    std::ifstream(std::filesystem::path(reader.get_path()) / files.front()) >> bytes;
    assert(bytes == expected);
  };

  write(*store, 4, "first");
  auto* old = store->open();
  assert(old);
  const auto old_path = old->get_path();
  write(*store, 5, "second");
  read(*old, 4, "first");

  auto busy = create();
  assert(busy && busy->init() != 0);
  assert(busy->close(old) == EINVAL);

  auto* incomplete = store->create();
  assert(incomplete);
  const auto incomplete_path = incomplete->get_path();
  assert(busy->close(incomplete) == EINVAL && std::filesystem::exists(incomplete_path));
  assert(store->close(incomplete) != 0);
  assert(!std::filesystem::exists(incomplete_path));

#ifdef QUORUMKIT_BRAFT_SNAPSHOT_META_TABLE
  auto* failed = dynamic_cast<braft::LocalSnapshotWriter*>(store->create());
  assert(failed);
  const auto failed_path = std::filesystem::path(failed->get_path());
  assert(std::filesystem::create_directory(failed_path / "__raft_snapshot_meta.tmp"));
  assert(failed->sync() != 0 && failed->error_code() == EIO);
  assert(store->close(failed) == EIO && !std::filesystem::exists(failed_path));
#endif

  assert(!braft::SnapshotStorage::destroy(uri).ok());
  assert(store->close(old) == 0 && !std::filesystem::exists(old_path));
  store.reset();

  assert(busy->init() == 0);
#ifdef QUORUMKIT_BRAFT_SNAPSHOT_META_TABLE
  Server serving;
  auto* local = dynamic_cast<braft::LocalSnapshotStorage*>(busy.get());
  assert(local);
  local->set_server_addr(serving.peer().addr);
#endif

  auto* latest = busy->open();
  assert(latest);
  read(*latest, 5, "second");
  std::error_code ec;
  auto files = quorumkit::braft::SnapshotFiles::Open(latest->get_path(), {.reader_id = -15}, ec);
  assert(files && !ec);
#ifdef QUORUMKIT_BRAFT_SNAPSHOT_META_TABLE
  const auto offered = latest->generate_uri_for_copy();
  assert(!offered.empty() && latest->generate_uri_for_copy() == offered);
  braft::LocalSnapshotStorage sink((data.Path() / "served").string());
  assert(sink.init() == 0);
  const auto refuse_manifest_only = [&]<class Storage>(Storage& storage) {
    if constexpr (requires { storage.set_copy_file(false); }) {
      storage.set_copy_file(false);
      assert(!storage.copy_from(offered) && errno == EOPNOTSUPP);
      storage.set_copy_file(true);
    }
  };
  refuse_manifest_only(sink);

  auto* transferred = sink.copy_from(offered);
  assert(transferred);
  read(*transferred, 5, "second");
  assert(sink.close(transferred) == 0);
#endif

  assert(busy->close(latest) == 0);
#ifdef QUORUMKIT_BRAFT_SNAPSHOT_META_TABLE
  assert(!sink.copy_from(offered) && errno == ENOENT);
#endif
  busy.reset();

  std::atomic<bool> retry_next{true};
  std::atomic<bool> pause_next{false};
  std::promise<void> paused;
  std::promise<void> resume;
  auto resumed = resume.get_future();
  auto service = quorumkit::braft::MakeFileRpcService([&](auto method, auto packet, auto reply) {
    assert(method == quorumkit::braft::RpcMethod::kGetFile);
    if (retry_next.exchange(false)) {
      reply(std::make_error_code(std::errc::resource_unavailable_try_again), {});
      return;
    }

    if (pause_next.exchange(false)) {
      paused.set_value();
      assert(resumed.wait_for(kWait) == std::future_status::ready);
    }

    quorumkit::braft::RpcPacket response;
    auto ec = files->GetFile(packet, response);
    reply(ec, std::move(response));
  });
  brpc::Server server;
  assert(server.AddService(service.get(), brpc::SERVER_DOESNT_OWN_SERVICE) == 0);
  brpc::ServerOptions options;
  options.has_builtin_services = false;
  assert(server.Start("127.0.0.1:0", &options) == 0);
  const auto remote = "remote://" + std::string(butil::endpoint2str(server.listen_address()).c_str()) + "/-15";
#if defined(QUORUMKIT_BRAFT_SNAPSHOT_META_TABLE) && defined(QUORUMKIT_BRAFT_FILE_COPIER)
  braft::LocalSnapshotCopier idle;
  assert(idle.init(remote) == 0);
  idle.join();
  assert(!idle.get_reader());

  [&]<class Copier>(const Copier&) {
    if constexpr (requires { Copier(false); }) {
      Copier metadata_only(false);
      assert(metadata_only.init(remote) == 0);
      metadata_only.cancel();
      metadata_only.join();
      assert(!metadata_only.get_reader());
    }
  }(idle);
#endif

  const auto copy_uri = "local://" + (data.Path() / "copy").string();
  std::unique_ptr<braft::SnapshotStorage> copy(braft::SnapshotStorage::create(copy_uri));
  assert(copy && copy->init() == 0);
  scoped_refptr<TestThrottle> throttle(new TestThrottle(false));
  assert(copy->set_snapshot_throttle(throttle.get()) == 0);
  auto* copied = copy->copy_from(remote);
  assert(copied);
  read(*copied, 5, "second");
  assert(copy->close(copied) == 0);

  auto* copier = copy->start_to_copy_from(remote);
  assert(copier);
#if defined(QUORUMKIT_BRAFT_SNAPSHOT_META_TABLE) && defined(QUORUMKIT_BRAFT_FILE_COPIER)
  assert(dynamic_cast<braft::LocalSnapshotCopier*>(copier));
  assert(sink.close(copier) == EINVAL);
#endif

  copier->join();
  assert(copier->ok());
  copied = copier->get_reader();
  copier->join();
  assert(copied && copier->get_reader() == copied && copy->close(copier) == 0);
  read(*copied, 5, "second");
  assert(copy->close(copied) == 0);

  assert(throttle->reservations >= 3 && throttle->attempts == 0);
  assert(copy->set_snapshot_throttle(nullptr) == 0);
  assert(!copy->start_to_copy_from("file:///tmp/snapshot") && errno == EINVAL);
  write(*copy, 6, "newer");
  assert(!copy->copy_from(remote) && errno == ESTALE);
  auto* current = copy->open();
  assert(current);
  read(*current, 6, "newer");
  assert(copy->close(current) == 0);

  pause_next = true;
  auto* canceled = copy->start_to_copy_from(remote);
  assert(canceled && paused.get_future().wait_for(kWait) == std::future_status::ready);
  canceled->cancel();
  auto finished = std::async(std::launch::async, [canceled] { canceled->join(); });
  const auto joined = finished.wait_for(5s);
  resume.set_value();
  finished.get();
  assert(joined == std::future_status::ready && canceled->error_code() == ECANCELED && !canceled->get_reader());
  assert(copy->close(canceled) == 0);

  server.Stop(0);
  server.Join();
  files.reset();

  assert(braft::SnapshotStorage::destroy(uri).ok() && !std::filesystem::exists(path));
  assert(braft::SnapshotStorage::destroy(uri).ok());
}
#endif

void CreateRegisteredSnapshots() {
  static SnapshotDisk disk;
  static const TestSnapshotStorage extension(disk);
  braft::snapshot_storage_extension()->RegisterOrDie("factory-snapshot", &extension);

  const std::string uri = " factory-snapshot ://test- snapshot";
  std::unique_ptr<braft::SnapshotStorage> store(braft::SnapshotStorage::create(uri));
  assert(store && store->init() == 0);
  store.reset();

  const auto status = braft::SnapshotStorage::destroy(uri);
  assert(status.error_code() == EIO && status.error_str() == "Could not remove snapshot");
  assert(!braft::SnapshotStorage::create("factory-snapshot://rejected"));
  assert(!braft::SnapshotStorage::create("factory-snapshot"));
  assert(braft::SnapshotStorage::destroy("factory-snapshot").error_code() == EINVAL);
}

#ifdef QUORUMKIT_BRAFT_GC
void RemoveRegisteredSnapshots() {
  static SnapshotDisk disk;
  static const TestSnapshotStorage extension(disk);
  braft::snapshot_storage_extension()->RegisterOrDie("gc-snapshot", &extension);

  DataDirectory directory;
  Server server;
  App app;
  braft::Node node("remove-snapshot", server.peer());
  auto options = directory.Options(app);
  options.initial_conf.add_peer(server.peer());
  assert(node.init(options) == 0);
  app.WaitForLeader();
  assert(Submit(node, "last write") == 0);

  const braft::GCOptions gc{.vgid = "remove-snapshot_7",
                            .log_uri = options.log_uri,
                            .raft_meta_uri = options.raft_meta_uri,
                            .snapshot_uri = " gc-snapshot ://test- snapshot"};
  assert(braft::gc_raft_data(gc) == -1 && (errno == EAGAIN || errno == EWOULDBLOCK));
  assert(disk.removals == 0);
  node.shutdown(nullptr);
  node.join();

  const auto log = directory.Path() / "log";
  const auto meta = directory.Path() / "raft_meta";
  const auto staging = directory.Path() / "log.snapshot-stage";
  const auto abandoned = staging / "stage.abc123";
  const auto notes = staging / "notes";
  std::filesystem::create_directories(abandoned);
  std::ofstream(abandoned / "partial") << "unfinished download";
  std::ofstream(notes) << "leave this alone";

  assert(braft::gc_raft_data(gc) == -1 && errno == EIO);
  assert(disk.removals == 1 && std::filesystem::exists(log) && std::filesystem::exists(meta));
  assert(std::filesystem::exists(abandoned / "partial") && std::filesystem::exists(notes));

  disk.fail_remove = false;
  assert(braft::gc_raft_data(gc) == -1 && errno == ENOTEMPTY);
  assert(disk.removals == 2 && std::filesystem::exists(log) && std::filesystem::exists(meta));
  assert(!std::filesystem::exists(abandoned) && std::filesystem::exists(notes));

  assert(std::filesystem::remove(notes));
  assert(braft::gc_raft_data(gc) == 0);
  assert(disk.removals == 3 && !std::filesystem::exists(log) && !std::filesystem::exists(meta));
  assert(!std::filesystem::exists(staging));
}
#endif

void OpenRegisteredMetadata() {
  DataDirectory directory;
  Server server;
  static MetaDisk disk;
  static const TestMetaStorage extension(disk);
  braft::meta_storage_extension()->RegisterOrDie("test-meta", &extension);

  const auto options = [&](App& app) {
    auto result = directory.Options(app);
    result.initial_conf.add_peer(server.peer());
    result.raft_meta_uri = "test-meta://test- metadata";
    return result;
  };

  {
    App app;
    braft::Node node("custom-meta", server.peer());
    assert(node.init(options(app)) == ENOENT && disk.opens == 0);
  }

  std::filesystem::create_directory(directory.Path() / "log");
#ifdef QUORUMKIT_BRAFT_GC
  std::filesystem::create_directory(directory.Path() / "snapshot");
  const braft::GCOptions gc{.vgid = "custom-meta_7",
                            .log_uri = "local://" + (directory.Path() / "log").string(),
                            .raft_meta_uri = "test-meta://test- metadata",
                            .snapshot_uri = directory.SnapshotUri()};
#endif
  {
    App app;
    braft::Node node("custom-meta", server.peer());
    auto invalid = options(app);
    invalid.raft_meta_uri = "test-meta://unknown";
    assert(node.init(invalid) == ENOENT && disk.opens == 0);
  }

  int64_t term;
  {
    App app;
    braft::Node node("custom-meta", server.peer());
    assert(node.init(options(app)) == 0);
    term = app.WaitForLeader();
    assert(Submit(node, "original") == 0);

#ifdef QUORUMKIT_BRAFT_GC
    assert(braft::gc_raft_data(gc) == -1 && (errno == EAGAIN || errno == EWOULDBLOCK));
    assert(disk.removals == 0);
#endif

    App other;
    braft::Node same_route("custom-meta", server.peer());
    assert(same_route.init(options(other)) == EADDRINUSE);

    braft::Node same_store("other-meta", server.peer());
    const auto rc = same_store.init(options(other));
    assert(rc == EAGAIN || rc == EWOULDBLOCK);
    assert(disk.opens == 1);
  }
  assert(disk.closes == 1 && disk.term == term && disk.vote == server.peer());

  disk.fail_save = true;
  {
    App app;
    braft::Node node("custom-meta", server.peer());
    assert(node.init(options(app)) == 0);
    app.WaitForFailure(braft::ERROR_TYPE_LOG, EIO);
    assert(!node.is_leader());
  }
  assert(disk.closes == 2 && disk.term == term && disk.vote == server.peer());

  disk.fail_save = false;
  {
    App app;
    braft::Node node("custom-meta", server.peer());
    assert(node.init(options(app)) == 0 && app.WaitForLeader() > term);
    braft::UserLog log;
    assert(node.read_committed_user_log(1, &log).ok() && log.log_data().to_string() == "original");
  }
  assert(disk.opens == 3 && disk.closes == 3);
  assert(!std::filesystem::exists(directory.Path() / "raft_meta"));
#ifdef QUORUMKIT_BRAFT_GC
  disk.fail_remove = true;
  assert(braft::gc_raft_data(gc) == -1 && errno == EIO);
  assert(!std::filesystem::exists(directory.Path() / "log"));
  assert(!std::filesystem::exists(directory.Path() / "snapshot"));
  assert(disk.removals == 1 && disk.term > term && disk.vote == server.peer());

  disk.fail_remove = false;
  assert(braft::gc_raft_data(gc) == 0);
  assert(disk.removals == 2 && disk.term == 1 && disk.vote.is_empty());
#endif
}

#ifdef QUORUMKIT_BRAFT_MERGED_META
void CreateMergedMetadata() {
  DataDirectory data;
  const auto path = data.Path() / "merged";
  const auto uri = "local-merged://" + path.string();
  const braft::PeerId peer("127.0.0.1:8210:7");
  const auto open = [&] { return std::unique_ptr<braft::RaftMetaStorage>(braft::RaftMetaStorage::create(uri)); };
  auto store = open();
  assert(store && !std::filesystem::exists(path));
  assert(store->init().ok());
  assert(std::filesystem::exists(path / "CURRENT"));

  int64_t term = 0;
  braft::PeerId vote;
  assert(store->get_term_and_votedfor(&term, &vote, "first_7").ok());
  assert(term == 1 && vote.is_empty());
  assert(store->set_term_and_votedfor(8, peer, "first_7").ok());
  assert(store->get_term_and_votedfor(&term, &vote, "second_7").ok());
  assert(term == 1 && vote.is_empty());
  assert(store->set_term_and_votedfor(9, {}, "second_7").ok());

  auto reopened = open();
  assert(reopened && reopened->init().ok());
  assert(!reopened->get_term_and_votedfor(&term, &vote, "first_7").ok());
  assert(!braft::RaftMetaStorage::destroy(uri, "first_7").ok());
  store.reset();

  assert(reopened->get_term_and_votedfor(&term, &vote, "first_7").ok());
  assert(term == 8 && vote == peer);
  reopened.reset();

  auto other = open();
  assert(other && other->init().ok());
  assert(other->get_term_and_votedfor(&term, &vote, "second_7").ok());
  assert(term == 9 && vote.is_empty());
  assert(braft::RaftMetaStorage::destroy(uri, "first_7").ok());
  assert(braft::RaftMetaStorage::destroy(uri, "first_7").ok());
  assert(other->get_term_and_votedfor(&term, &vote, "first_7").ok());
  assert(term == 1 && vote.is_empty());
  assert(other->get_term_and_votedfor(&term, &vote, "second_7").ok());
  assert(term == 9 && vote.is_empty());
}

void CreateMixedMetadata() {
  DataDirectory data;
  const auto path = data.Path() / "flat";
  const auto db = data.Path() / "merged";
  const auto flat_uri = "local://" + path.string();
  const auto merged_uri = "local-merged://" + db.string();
  const auto mixed_uri = "local-mixed://merged_path=" + db.string() + "&&single_path=" + path.string();
  const auto open = [](const std::string& uri) {
    auto store = std::unique_ptr<braft::RaftMetaStorage>(braft::RaftMetaStorage::create(uri));
    assert(store && store->init().ok());
    return store;
  };

  const braft::PeerId first("127.0.0.1:8210:7");
  const braft::PeerId second("127.0.0.1:8211:7");
  auto flat = open(flat_uri);
  assert(flat->set_term_and_votedfor(7, first, "group_7").ok());
  flat.reset();

  auto mixed = open(mixed_uri);
  int64_t term = 0;
  braft::PeerId vote;
  assert(mixed->get_term_and_votedfor(&term, &vote, "group_7").ok());
  assert(term == 7 && vote == first);
  assert(mixed->set_term_and_votedfor(8, second, "group_7").ok());
  assert(!braft::RaftMetaStorage::destroy(mixed_uri, "group_7").ok());
  mixed.reset();

  auto merged = open(merged_uri);
  assert(merged->get_term_and_votedfor(&term, &vote, "group_7").ok());
  assert(term == 8 && vote == second);
  assert(merged->set_term_and_votedfor(8, second, "other_7").ok());
  assert(merged->set_term_and_votedfor(9, first, "group_7").ok());
  assert(!braft::RaftMetaStorage::destroy(mixed_uri, "group_7").ok());
  assert(std::filesystem::exists(path / "raft_meta"));

  mixed = open(mixed_uri);
  assert(!mixed->set_term_and_votedfor(10, second, "group_7").ok());
  mixed.reset();
  flat = open(flat_uri);
  assert(flat->get_term_and_votedfor(&term, &vote, "group_7").ok());
  assert(term == 8 && vote == second);
  flat.reset();
  merged.reset();

  mixed = open(mixed_uri);
  assert(mixed->get_term_and_votedfor(&term, &vote, "group_7").ok());
  assert(term == 9 && vote == first);
  mixed.reset();

  flat = open(flat_uri);
  assert(flat->get_term_and_votedfor(&term, &vote, "group_7").ok());
  assert(term == 9 && vote == first);
  assert(flat->set_term_and_votedfor(9, {}, "group_7").ok());
  flat.reset();

  mixed = open(mixed_uri);
  assert(mixed->get_term_and_votedfor(&term, &vote, "group_7").ok());
  assert(term == 9 && vote == first);
  const auto blocked = path / "raft_meta.quorumkit.tmp";
  assert(std::filesystem::create_directory(blocked));
  assert(!mixed->set_term_and_votedfor(10, second, "group_7").ok());
  assert(!mixed->get_term_and_votedfor(&term, &vote, "group_7").ok());
  mixed.reset();
  assert(std::filesystem::remove(blocked));

  merged = open(merged_uri);
  assert(merged->get_term_and_votedfor(&term, &vote, "group_7").ok());
  assert(term == 9 && vote == first);
  merged.reset();

  flat = open(flat_uri);
  assert(flat->get_term_and_votedfor(&term, &vote, "group_7").ok());
  assert(term == 9 && vote == first);
  assert(flat->set_term_and_votedfor(9, second, "group_7").ok());
  flat.reset();

  mixed = open(mixed_uri);
  assert(mixed->get_term_and_votedfor(&term, &vote, "group_7").error_code() == EILSEQ);
  assert(!mixed->set_term_and_votedfor(9, second, "group_7").ok());
  mixed.reset();

  const auto alias = "local-mixed://merged_path=" + db.string() + "&&single_path=" + db.string();
  std::unique_ptr<braft::RaftMetaStorage> invalid(braft::RaftMetaStorage::create(alias));
  assert(invalid && !invalid->init().ok() && !braft::RaftMetaStorage::destroy(alias, "group_7").ok());

  assert(braft::RaftMetaStorage::destroy(mixed_uri, "group_7").ok());
  assert(braft::RaftMetaStorage::destroy(mixed_uri, "group_7").ok());
  assert(!std::filesystem::exists(path));
  merged = open(merged_uri);
  assert(merged->get_term_and_votedfor(&term, &vote, "group_7").ok());
  assert(term == 1 && vote.is_empty());
  assert(merged->get_term_and_votedfor(&term, &vote, "other_7").ok());
  assert(term == 8 && vote == second);
}

void OpenMergedMetadata() {
  DataDirectory store;
  Server server;
  const auto metadata = store.Path() / "metadata";
  const auto flat = store.Path() / "flat";
  std::filesystem::create_directory(metadata);
  std::filesystem::create_directory(flat);
  const auto open = [&](App& app, braft::Node& node, std::string_view log, bool mixed) {
    const auto records = store.Path() / log;
    std::filesystem::create_directory(records);
    auto options = store.Options(app);
    options.log_uri = "local://" + records.string();
    options.raft_meta_uri = mixed ? "local-mixed://merged_path=" + metadata.string() + "&&single_path=" + flat.string()
                                  : "local-merged://" + metadata.string();
    options.initial_conf.add_peer(server.peer());
    return node.init(options);
  };

  App other;
  braft::Node other_node("other", server.peer());
  int64_t term;
  {
    App app;
    braft::Node node("merged", server.peer());
    assert(open(app, node, "first", true) == 0);
    assert(open(other, other_node, "second", false) == 0);
    term = app.WaitForLeader();
    (void)other.WaitForLeader();
    assert(Submit(node, "first") == 0);
    assert(Submit(other_node, "other") == 0);
  }

  App recovered;
  braft::Node reopened("merged", server.peer());
  assert(open(recovered, reopened, "first", true) == 0);
  assert(recovered.WaitForLeader() > term);
  braft::UserLog log;
  assert(reopened.read_committed_user_log(1, &log).ok());
  assert(log.log_data().to_string() == "first");
}

#ifdef QUORUMKIT_BRAFT_GC
void RemoveMergedMetadata(bool mixed) {
  DataDirectory store;
  Server server;
  const auto db = store.Path() / "shared";
  const auto flat = store.Path() / "flat";
  const auto records = store.Path() / "first";
  const auto other_records = store.Path() / "other";
  for (const auto& path : {db, flat, records, other_records}) {
    assert(std::filesystem::create_directory(path));
  }

  App app;
  App other_app;
  auto options = store.Options(app);
  options.initial_conf.add_peer(server.peer());
  options.log_uri = "local://" + records.string();
  options.raft_meta_uri = mixed ? "local-mixed://merged_path=" + db.string() + "&&single_path=" + flat.string()
                                : "local-merged://" + db.string();
  auto other_options = options;
  other_options.fsm = &other_app;
  other_options.log_uri = "local://" + other_records.string();
  other_options.raft_meta_uri = "local-merged://" + db.string();

  braft::Node node("remove", server.peer());
  braft::Node other("keep", server.peer());
  assert(node.init(options) == 0 && other.init(other_options) == 0);
  const auto term = app.WaitForLeader();
  assert(other_app.WaitForLeader() == term);
  assert(Submit(node, "discard") == 0 && Submit(other, "keep") == 0);

  const braft::GCOptions gc{
      .vgid = "remove_7", .log_uri = options.log_uri, .raft_meta_uri = options.raft_meta_uri, .snapshot_uri = {}};
  auto row_only = gc;
  row_only.log_uri = "local://" + (store.Path() / "absent").string();
  row_only.raft_meta_uri = other_options.raft_meta_uri;
  assert(braft::gc_raft_data(row_only) == -1 && errno == EBUSY);
  assert(braft::gc_raft_data(gc) == -1);

  node.shutdown(nullptr);
  node.join();
  const auto empty = store.Path() / "empty";
  assert(std::filesystem::create_directory(empty));
  auto wrong_db = gc;
  wrong_db.raft_meta_uri = "local-merged://" + empty.string();
  assert(braft::gc_raft_data(wrong_db) == -1 && errno == ENOENT);
  assert(std::filesystem::is_empty(empty) && std::filesystem::exists(records));

  assert(braft::gc_raft_data(gc) == 0);
  assert(!std::filesystem::exists(records));
  assert(std::filesystem::exists(flat) == !mixed);
  assert(std::filesystem::is_regular_file(db / "CURRENT"));
  assert(braft::gc_raft_data(gc) == 0);
  assert(Submit(other, "still open") == 0);

  assert(std::filesystem::create_directory(records));
  if (mixed) {
    assert(std::filesystem::create_directory(flat));
  }

  App fresh;
  options.fsm = &fresh;
  braft::Node reopened("remove", server.peer());
  assert(reopened.init(options) == 0);
  assert(fresh.WaitForLeader() == term);
  assert(Submit(reopened, "fresh") == 0);
  braft::UserLog log;
  assert(reopened.read_committed_user_log(1, &log).ok());
  assert(log.log_data().to_string() == "fresh");

  other.shutdown(nullptr);
  other.join();
  App recovered;
  other_options.fsm = &recovered;
  braft::Node kept("keep", server.peer());
  assert(kept.init(other_options) == 0);
  assert(recovered.WaitForLeader() > term);
  assert(kept.read_committed_user_log(1, &log).ok());
  assert(log.log_data().to_string() == "keep");
  assert(kept.read_committed_user_log(3, &log).ok());
  assert(log.log_data().to_string() == "still open");
}
#endif
#endif

braft::BootstrapOptions OptionsForBootstrap(const std::filesystem::path& root, const braft::PeerId& peer, App& app,
                                            int64_t snapshot_index) {
  braft::BootstrapOptions bootstrap;
  bootstrap.group_conf.add_peer(peer);
  bootstrap.last_log_index = snapshot_index;
  bootstrap.fsm = &app;
  bootstrap.log_uri = "local://" + (root / "log").string();
  bootstrap.raft_meta_uri = "local://" + (root / "raft_meta").string();
  if (snapshot_index != 0) {
    bootstrap.snapshot_uri = "local://" + (root / "snapshot").string();
  }

  return bootstrap;
}

void BootstrapReplica(int64_t snapshot_index) {
  DataDirectory directory;
  Server server;
  App seed(snapshot_index == 0 ? std::vector<std::string>{} : std::vector<std::string>{"checkpoint"});
  const auto bootstrap = OptionsForBootstrap(directory.Path(), server.peer(), seed, snapshot_index);
  assert(braft::bootstrap(bootstrap) == 0 && seed.closed == 1);
  assert(braft::bootstrap(bootstrap) == -1 && seed.closed == 1);

  App app;
  braft::Node node("bootstrap", server.peer());
  auto options = directory.Options(app);
  options.snapshot_uri = bootstrap.snapshot_uri;
  options.snapshot_interval_s = 0;
  const int opened = node.init(options);
  if (opened != 0) {
    std::cerr << "Bootstrap reopen failed at snapshot " << snapshot_index << ": " << opened << ' '
              << std::generic_category().message(opened) << '\n';
  }
  assert(opened == 0);
#ifdef QUORUMKIT_BRAFT_CPP_SNAPSHOTS
  assert(app.restores == (snapshot_index == 0 ? 0 : 1));
#endif
  assert(braft::bootstrap(bootstrap) == -1);
  assert(app.WaitForLeader() > 1);
  assert(Submit(node, "new write") == 0);
  if (snapshot_index == 0) {
    app.WaitForDataAndVoters({"new write"}, 1);
  } else {
    app.WaitForDataAndVoters({"checkpoint", "new write"}, 1);
  }
}

void BootstrapRegisteredMetadata(int64_t snapshot_index) {
  static MetaDisk disk;
  static const TestMetaStorage extension(disk);
  static const int registered = braft::meta_storage_extension()->RegisterOrDie("bootstrap-meta", &extension);
  (void)registered;

  DataDirectory directory;
  const auto log_path = directory.Path() / "log";
  std::filesystem::create_directory(log_path);
  if (snapshot_index != 0) {
    std::filesystem::create_directory(directory.Path() / "snapshot");
  }

  const braft::PeerId peer("127.0.0.1:8401:7");
  App seed({"checkpoint"});
  auto options = OptionsForBootstrap(directory.Path(), peer, seed, snapshot_index);
  options.raft_meta_uri = "bootstrap-meta://test-metadata";
  disk = {.term = 0, .vote = {}, .key = "_0", .fail_load = true};

  assert(braft::bootstrap(options) == -1 && seed.closed == 0);
  assert(disk.opens == 1 && disk.closes == 1 && disk.term == 0);

  // Stock bootstrap writes term one for a zero row and asks the caller
  // to reopen. A failed write must leave both the row and the log alone.
  disk.fail_load = false;
  disk.fail_save = true;
  assert(braft::bootstrap(options) == -1 && seed.closed == 0);
  assert(disk.term == 0);

  disk.fail_save = false;
  assert(braft::bootstrap(options) == -1 && seed.closed == 0);
  assert(disk.term == 1 && disk.vote.is_empty());
  assert(disk.opens == 3 && disk.closes == 3);
  {
    std::error_code error;
    auto log = quorumkit::braft::SegmentLog::Open(log_path, {}, error);
    assert(log && !error && log->FirstIndex() == 1 && log->LastIndex() == 0);
  }

  disk.term = 6;
  disk.vote = peer;
  assert(braft::bootstrap(options) == 0 && seed.closed == 1);
  assert(disk.term == 6 && disk.vote == peer && disk.opens == 4 && disk.closes == 4);
  assert(!std::filesystem::exists(directory.Path() / "raft_meta"));
  assert(braft::bootstrap(options) == -1 && seed.closed == 1 && disk.opens == 4);

  std::error_code error;
  auto log = quorumkit::braft::SegmentLog::Open(log_path, {}, error);
  const auto index = snapshot_index + 1;
  assert(log && !error && log->FirstIndex() == index && log->LastIndex() == index);
  assert(log->Term(index) == 6 && log->Type(index) == quorumkit::braft::EntryType::kConfiguration);
}

#ifdef QUORUMKIT_BRAFT_MERGED_META
void BootstrapSharedMetadata() {
  const braft::PeerId peer("127.0.0.1:8401:7");
  for (bool mixed : {false, true}) {
    for (const auto seed_term : {std::optional<int64_t>{}, std::optional<int64_t>{0}, std::optional<int64_t>{6}}) {
      DataDirectory directory;
      const auto log_path = directory.Path() / "log";
      const auto flat = directory.Path() / "raft_meta";
      const auto db = directory.Path() / "merged";
      std::filesystem::create_directory(log_path);
      std::filesystem::create_directory(flat);
      std::filesystem::create_directory(db);

      const auto merged_uri = "local-merged://" + db.string();
      const auto uri =
          mixed ? "local-mixed://merged_path=" + db.string() + "&&single_path=" + flat.string() : merged_uri;
      {
        std::unique_ptr<braft::RaftMetaStorage> metadata(braft::RaftMetaStorage::create(merged_uri));
        assert(metadata && metadata->init().ok());
        assert(metadata->set_term_and_votedfor(8, peer, "other_7").ok());
      }

      if (seed_term) {
        std::unique_ptr<braft::RaftMetaStorage> metadata(braft::RaftMetaStorage::create(uri));
        assert(metadata && metadata->init().ok());
        assert(metadata->set_term_and_votedfor(*seed_term, peer, "_0").ok());
      }

      App seed;
      auto options = OptionsForBootstrap(directory.Path(), peer, seed, 0);
      options.raft_meta_uri = uri;
      if (seed_term == 0) {
        assert(braft::bootstrap(options) == -1 && seed.closed == 0);
        std::error_code error;
        auto empty = quorumkit::braft::SegmentLog::Open(log_path, {}, error);
        assert(empty && !error && empty->FirstIndex() == 1 && empty->LastIndex() == 0);
      }

      assert(braft::bootstrap(options) == 0 && seed.closed == 1);
      const int64_t initial_term = seed_term == 6 ? 6 : 1;
      const auto vote = seed_term == 6 ? peer : braft::PeerId{};
      std::unique_ptr<braft::RaftMetaStorage> reopened(braft::RaftMetaStorage::create(merged_uri));
      assert(reopened && reopened->init().ok());
      int64_t term = -1;
      braft::PeerId voted_for;
      assert(reopened->get_term_and_votedfor(&term, &voted_for, "_0").ok() && term == initial_term &&
             voted_for == vote);
      assert(reopened->get_term_and_votedfor(&term, &voted_for, "other_7").ok() && term == 8 && voted_for == peer);
      if (mixed) {
        quorumkit::braft::HardState state;
        assert(!quorumkit::braft::LoadHardState(flat, state) && state.term == initial_term);
        assert(state.voted_for == (vote.is_empty() ? std::nullopt : std::optional{vote.to_string()}));
      }

      std::error_code error;
      auto log = quorumkit::braft::SegmentLog::Open(log_path, {}, error);
      assert(log && !error && log->FirstIndex() == 1 && log->LastIndex() == 1);
      assert(log->Term(1) == initial_term && log->Type(1) == quorumkit::braft::EntryType::kConfiguration);
    }
  }
}
#endif

#ifdef QUORUMKIT_BRAFT_CPP_SNAPSHOTS
void FailBootstrapSnapshot() {
  DataDirectory directory;
  App seed({"checkpoint"});
  seed.fail_snapshot = true;
  const auto options = OptionsForBootstrap(directory.Path(), braft::PeerId("127.0.0.1:8401:7"), seed, 42);
  assert(braft::bootstrap(options) == -1);
  assert(seed.closed == 1);
  assert(std::filesystem::is_empty(directory.Path() / "raft_meta"));
  assert(std::filesystem::is_empty(directory.Path() / "snapshot"));

  // Only the empty log index was written. A new state machine can retry.
  App retry({"checkpoint"});
  const auto retry_options = OptionsForBootstrap(directory.Path(), braft::PeerId("127.0.0.1:8401:7"), retry, 42);
  assert(braft::bootstrap(retry_options) == 0 && retry.closed == 1);
}

void BootstrapRegisteredSnapshot() {
  static SnapshotDisk disk;
  static const TestSnapshotStorage extension(disk);
  braft::snapshot_storage_extension()->RegisterOrDie("bootstrap-snapshot", &extension);

  DataDirectory directory;
  DataDirectory images;
  Server server;
  const auto log = directory.Path() / "log";
  const auto meta = directory.Path() / "raft_meta";
  const auto snapshot = images.Path() / "snapshot";
  std::filesystem::create_directory(log);
  std::filesystem::create_directory(meta);
  const auto uri = "bootstrap-snapshot://" + snapshot.string();

  App seed({"checkpoint"});
  auto bootstrap = OptionsForBootstrap(directory.Path(), server.peer(), seed, 42);
  bootstrap.snapshot_uri = uri;
  seed.fail_snapshot = true;
  assert(braft::bootstrap(bootstrap) == -1 && seed.closed == 1);
  assert(std::filesystem::is_empty(meta) && std::filesystem::is_empty(snapshot));

  App retry({"checkpoint"});
  bootstrap.fsm = &retry;
  assert(braft::bootstrap(bootstrap) == 0 && retry.closed == 1);
  assert(!std::filesystem::exists(directory.Path() / "snapshot"));

  DataDirectory other;
  std::filesystem::create_directory(other.Path() / "log");
  std::filesystem::create_directory(other.Path() / "raft_meta");
  App stale({"stale"});
  auto duplicate = OptionsForBootstrap(other.Path(), server.peer(), stale, 43);
  duplicate.snapshot_uri = uri;
  assert(braft::bootstrap(duplicate) == -1 && stale.closed == 0);
  assert(std::filesystem::is_empty(other.Path() / "raft_meta"));

  const auto options_for = [&](App& app) {
    auto options = directory.Options(app);
    options.snapshot_uri = uri;
    options.snapshot_interval_s = 0;
    return options;
  };
  {
    App app;
    braft::Node node("bootstrap-snapshot", server.peer());
    assert(node.init(options_for(app)) == 0 && app.restores == 1);
    assert(app.WaitForLeader() > 1);
    assert(Submit(node, "new write") == 0);
    app.WaitForDataAndVoters({"checkpoint", "new write"}, 1);

    Done refused;
    app.fail_snapshot = true;
    node.snapshot(&refused);
    assert(refused.Result() == EIO);

    Done saved;
    node.snapshot(&saved);
    assert(saved.Result() == 0);
    node.shutdown(nullptr);
    node.join();
    assert(app.closed == 1);
  }

  App reopened;
  braft::Node node("bootstrap-snapshot", server.peer());
  assert(node.init(options_for(reopened)) == 0 && reopened.restores == 1);
  assert(reopened.RestoredVoters() == std::vector{server.peer()});
  reopened.WaitForDataAndVoters({"checkpoint", "new write"}, 1);
}

void SkipSnapshotsBelowMinimumGap() {
  GFLAGS_NAMESPACE::FlagSaver flags;
  DataDirectory directory;
  Server server;
  const auto snapshots = directory.Path() / "snapshot";
  const auto options_for = [&](App& app) {
    auto options = directory.Options(app);
    options.initial_conf.add_peer(server.peer());
    options.snapshot_uri = directory.SnapshotUri();
    options.snapshot_interval_s = 0;
    return options;
  };
  const auto capture = [](braft::Node& node) {
    Done saved;
    node.snapshot(&saved);
    assert(saved.Result() == 0);
  };
  const auto index = [&]() -> int64_t {
    std::optional<quorumkit::braft::PublishedSnapshot> latest;
    assert(!quorumkit::braft::LoadLatestSnapshot(snapshots, latest));
    return latest ? latest->manifest.index : 0;
  };

  {
    App app;
    braft::Node node("snapshot-gap", server.peer());
    assert(!GFLAGS_NAMESPACE::SetCommandLineOption("raft_do_snapshot_min_index_gap", "0").empty());
    assert(node.init(options_for(app)) == EINVAL);
    assert(!GFLAGS_NAMESPACE::SetCommandLineOption("raft_do_snapshot_min_index_gap", "3").empty());
    assert(node.init(options_for(app)) == 0);
    app.WaitForLeader();
    assert(Submit(node, "one") == 0);
    capture(node);
    assert(index() == 0);

    assert(Submit(node, "two") == 0);
    capture(node);
    assert(index() == 3);
    assert(Submit(node, "three") == 0);
    capture(node);
    assert(index() == 3);
    node.shutdown(nullptr);
    node.join();
  }

  App app;
  braft::Node node("snapshot-gap", server.peer());
  assert(node.init(options_for(app)) == 0);
  app.WaitForLeader();
  capture(node);
  assert(index() == 3);
  assert(Submit(node, "four") == 0);
  capture(node);
  assert(index() == 6);
}

void CaptureAndReopen(bool separate) {
  DataDirectory directory;
  DataDirectory snapshots;
  Server server;
#ifdef QUORUMKIT_BRAFT_FILE_SYSTEM
  scoped_refptr<braft::FileSystemAdaptor> fs = braft::default_file_system();
#endif
  if (separate) {
    std::filesystem::create_directory(directory.Path() / "log");
    std::filesystem::create_directory(directory.Path() / "raft_meta");
    std::filesystem::create_directory(snapshots.Path() / "snapshot");
  }

  const auto make_options = [&](App& app) {
    auto options = directory.Options(app);
    options.snapshot_uri = (separate ? snapshots : directory).SnapshotUri();
    options.snapshot_interval_s = 0;
#ifdef QUORUMKIT_BRAFT_FILE_SYSTEM
    options.snapshot_file_system_adaptor = &fs;
#endif
    return options;
  };
  {
    App app;
    braft::Node node("snapshots", server.peer());
    auto options = make_options(app);
    options.initial_conf.add_peer(server.peer());
#ifdef QUORUMKIT_BRAFT_FILE_SYSTEM
    class CustomFileSystem final : public braft::PosixFileSystemAdaptor {};
    scoped_refptr<braft::FileSystemAdaptor> custom = new CustomFileSystem;
    auto unsupported = options;
    unsupported.snapshot_file_system_adaptor = &custom;
    assert(node.init(unsupported) == ENOTSUP);
#endif
    assert(node.init(options) == 0);
    (void)app.WaitForLeader();
    assert(Submit(node, "checkpoint") == 0);

    app.fail_snapshot = true;
    Done failed;
    node.snapshot(&failed);
    assert(failed.Result() == EIO);

    Done saved;
    node.snapshot(&saved);
    assert(saved.Result() == 0);
    assert(Submit(node, "suffix") == 0);
  }

  if (!separate) {
    App failed;
    failed.fail_restore = true;
    braft::Node node("snapshots", server.peer());
    assert(node.init(make_options(failed)) == EIO);
    assert(failed.restores == 1 && failed.RestoredVoters().empty());
  }

  App recovered;
  braft::Node node("snapshots", server.peer());
  assert(node.init(make_options(recovered)) == 0 && recovered.restores == 1);
  assert(recovered.RestoredVoters() == std::vector{server.peer()});
  (void)recovered.WaitForLeader();
  assert(Submit(node, "reopened") == 0);
  recovered.WaitForDataAndVoters({"checkpoint", "suffix", "reopened"}, 1);

  braft::UserLog log;
  assert(node.read_committed_user_log(1, &log).error_code() == braft::ELOGDELETED);
  braft::NodeStatus status;
  node.get_status(&status);
  assert(node.read_committed_user_log(status.first_index, &log).ok());
  assert(log.log_data().to_string() == "suffix");
  node.shutdown(nullptr);
  node.join();

  if (!separate) {
    std::optional<quorumkit::braft::PublishedSnapshot> joint;
    assert(!quorumkit::braft::LoadLatestSnapshot(directory.Path() / "snapshot", joint) && joint);
    joint->manifest.old_peers = {server.peer().to_string(), "127.0.0.1:1:7"};
    assert(!quorumkit::braft::SaveSnapshotManifest(joint->directory, joint->manifest));

    App restored;
    braft::Node joint_node("snapshots", server.peer());
    assert(joint_node.init(make_options(restored)) == 0);
    assert(restored.restores == 1 && restored.RestoredVoters().empty());
  }

#ifdef QUORUMKIT_BRAFT_GC
  const auto snapshot_dir = (separate ? snapshots : directory).Path() / "snapshot";
  std::optional<quorumkit::braft::PublishedSnapshot> latest;
  assert(!quorumkit::braft::LoadLatestSnapshot(snapshot_dir, latest) && latest);
  std::error_code error;
  auto reader = quorumkit::braft::SnapshotFiles::Open(latest->directory, {.reader_id = 1}, error);
  assert(reader && !error);

  const auto options = make_options(recovered);
  const braft::GCOptions gc{.vgid = "snapshots_7",
                            .log_uri = options.log_uri,
                            .raft_meta_uri = options.raft_meta_uri,
                            .snapshot_uri = options.snapshot_uri};
  assert(braft::gc_raft_data(gc) == -1 && errno == EWOULDBLOCK);
  assert(std::filesystem::exists(latest->directory));
  assert(std::filesystem::exists(directory.Path() / "log"));
  reader.reset();
  assert(braft::gc_raft_data(gc) == 0);
  assert(!std::filesystem::exists(snapshot_dir));
#endif
}

void LimitSnapshotThroughput() {
  GFLAGS_NAMESPACE::FlagSaver restore_flags;
  assert(!GFLAGS_NAMESPACE::SetCommandLineOption("raft_max_install_snapshot_tasks_num", "1").empty());
  assert(!GFLAGS_NAMESPACE::SetCommandLineOption("raft_minimal_throttle_threshold_mb", "0").empty());
  scoped_refptr<braft::ThroughputSnapshotThrottle> throttle = new braft::ThroughputSnapshotThrottle(128, 1);
  assert(throttle->get_throughput() == 128 && throttle->get_cycle() == 1);
  assert(throttle->throttled_by_throughput(256) == 128);
  throttle->return_unused_throughput(128, 32, 0);
  assert(throttle->throttled_by_throughput(64) == 64);

  assert(throttle->add_one_more_task(false));
  assert(!throttle->add_one_more_task(false));
  assert(throttle->add_one_more_task(true));
  throttle->finish_one_task(true);
  assert(!throttle->add_one_more_task(false));
  throttle->finish_one_task(false);
  assert(throttle->add_one_more_task(false));
  throttle->finish_one_task(false);
}

#ifdef QUORUMKIT_BRAFT_LOG_ENTRIES
struct LegacyLogDisk {
  int64_t first = 1;
  std::vector<scoped_refptr<braft::LogEntry>> entries;
  std::atomic<bool> fail_append = false;
  unsigned opens = 0;
  unsigned closes = 0;
  unsigned removals = 0;
  bool fail_remove = false;
};

class TestLogStorage final : public braft::LogStorage {
 public:
  explicit TestLogStorage(LegacyLogDisk& disk) : disk_(disk) {}
  ~TestLogStorage() override { ++disk_.closes; }

  int init(braft::ConfigurationManager* history) override { return history ? 0 : EINVAL; }
  int64_t first_log_index() override { return disk_.first; }
  int64_t last_log_index() override { return disk_.first - 1 + static_cast<int64_t>(disk_.entries.size()); }

  braft::LogEntry* get_entry(int64_t index) override {
    if (index < first_log_index() || index > last_log_index()) {
      return nullptr;
    }

    auto* entry = disk_.entries.at(index - disk_.first).get();
    entry->AddRef();
    return entry;
  }

  int64_t get_term(int64_t index) override {
    return index < first_log_index() || index > last_log_index() ? 0 : disk_.entries.at(index - disk_.first)->id.term;
  }

  int append_entry(const braft::LogEntry*) override { return ENOTSUP; }

  int append_entries(const std::vector<braft::LogEntry*>& entries, braft::IOMetric*) override {
    if (disk_.fail_append) {
      return 0;
    }

    for (auto* entry : entries) {
      assert(entry->id.index == last_log_index() + 1);
      disk_.entries.emplace_back(entry);
    }

    return static_cast<int>(entries.size());
  }

  int truncate_prefix(int64_t first) override {
    if (first > last_log_index()) {
      return reset(first);
    }

    disk_.entries.erase(disk_.entries.begin(), disk_.entries.begin() + (first - disk_.first));
    disk_.first = first;
    return 0;
  }

  int truncate_suffix(int64_t last) override {
    disk_.entries.resize(last + 1 - disk_.first);
    return 0;
  }

  int reset(int64_t first) override {
    disk_.first = first;
    disk_.entries.clear();
    return 0;
  }

  braft::LogStorage* new_instance(const std::string& parameter) const override {
    if (parameter != "test-disk") {
      return nullptr;
    }

    ++disk_.opens;
    return new TestLogStorage(disk_);
  }

  butil::Status gc_instance(const std::string& parameter) const override {
    if (parameter != "test-disk") {
      return {ENOENT, "Unknown log store"};
    }

    assert(disk_.opens == disk_.closes);
    ++disk_.removals;
    if (disk_.fail_remove) {
      return {EIO, "Could not remove log"};
    }

    disk_.first = 1;
    disk_.entries.clear();
    return {};
  }

 private:
  LegacyLogDisk& disk_;
};

void CreateLocalLog() {
  DataDirectory data;
  const auto path = data.Path() / "nested" / "log";
  const auto uri = "local://" + path.string();
  const auto create = [&] { return std::unique_ptr<braft::LogStorage>(braft::LogStorage::create(uri)); };
  auto store = create();
  assert(store && !std::filesystem::exists(path));
  braft::ConfigurationManager history;
  assert(store->init(&history) == 0);
  assert(store->first_log_index() == 1 && store->last_log_index() == 0);
  assert(!store->get_entry(1) && store->get_term(1) == 0);

  const braft::PeerId first("127.0.0.1:8210:7");
  const braft::PeerId second("127.0.0.1:8211:7");
  scoped_refptr<braft::LogEntry> joint = new braft::LogEntry;
  joint->type = braft::ENTRY_TYPE_CONFIGURATION;
  joint->id = {1, 1};
  joint->peers = new std::vector<braft::PeerId>{first};
  joint->old_peers = new std::vector<braft::PeerId>{second};

  scoped_refptr<braft::LogEntry> command = new braft::LogEntry;
  command->type = braft::ENTRY_TYPE_DATA;
  command->id = {2, 2};
  assert(command->data.append("command") == 0);

  braft::IOMetric time;
  assert(store->append_entries({joint.get(), command.get()}, &time) == 2);
  assert(store->get_term(1) == 1 && store->get_term(2) == 2);
  auto* persisted = store->get_entry(2);
  assert(persisted && persisted->type == braft::ENTRY_TYPE_DATA && persisted->data.to_string() == "command");
  persisted->Release();

  auto busy = create();
  braft::ConfigurationManager recovered;
  assert(busy && busy->init(&recovered) != 0);
  assert(!braft::LogStorage::destroy(uri).ok());
  store.reset();

#ifdef QUORUMKIT_BRAFT_SEGMENT_READER
  {
    scoped_refptr<braft::Segment> open = new braft::Segment(path.string(), 1, 0);
    scoped_refptr<braft::Segment> closed = new braft::Segment(path.string(), 1, 2, 0);
    const auto open_path = path / "log_inprogress_00000000000000000001";
    const auto closed_path = path / "log_00000000000000000001_00000000000000000002";
    std::filesystem::copy_file(open_path, closed_path);
    assert(closed->load(nullptr) == 0 && closed->last_index() == 2);
    assert(!closed->get(0) && !closed->get(3));
    std::filesystem::remove(closed_path);

    const auto size = std::filesystem::file_size(open_path);
    std::ofstream(open_path, std::ios::binary | std::ios::app) << "tail";

    braft::ConfigurationManager configurations;
    assert(open->load(&configurations) == 0 && open->last_index() == 2);
    assert(std::filesystem::file_size(open_path) == size + 4);
    assert(configurations.last_configuration().old_conf.contains(second));
    auto* entry = open->get(2);
    assert(entry && entry->id.term == 2 && entry->data.to_string() == "command");
    entry->Release();
  }
#endif

  assert(busy->init(&recovered) == 0);
  braft::ConfigurationEntry configuration;
  recovered.get(2, &configuration);
  assert(configuration.id.index == 1 && configuration.conf.contains(first) && configuration.old_conf.contains(second));
  assert(busy->truncate_suffix(1) == 0);
  assert(!busy->get_entry(2) && busy->get_term(2) == 0);

  scoped_refptr<braft::LogEntry> noop = new braft::LogEntry;
  noop->type = braft::ENTRY_TYPE_NO_OP;
  noop->id = {2, 3};
  assert(busy->append_entry(noop.get()) == 0);
  assert(busy->truncate_prefix(2) == 0 && busy->first_log_index() == 2);
  assert(!busy->get_entry(1) && busy->get_term(2) == 3);
  assert(busy->reset(1) == 0);
  busy.reset();

  store = create();
  braft::ConfigurationManager empty;
  assert(store && store->init(&empty) == 0);
  assert(store->first_log_index() == 1 && store->last_log_index() == 0);
  assert(empty.last_configuration().empty());
  store.reset();
  assert(braft::LogStorage::destroy(uri).ok());
  assert(!std::filesystem::exists(path));
  assert(braft::LogStorage::destroy(uri).ok());
}

void CreateRegisteredLog() {
  static LegacyLogDisk disk;
  static const TestLogStorage extension(disk);
  braft::log_storage_extension()->RegisterOrDie("factory-log", &extension);

  const std::string uri = " factory-log ://test- disk";
  std::unique_ptr<braft::LogStorage> store(braft::LogStorage::create(uri));
  assert(store && disk.opens == 1 && disk.closes == 0);
  braft::ConfigurationManager history;
  assert(store->init(&history) == 0);
  assert(store->reset(7) == 0);
  store.reset();
  assert(disk.closes == 1);

  assert(braft::LogStorage::destroy("factory-log://other-disk").error_code() == ENOENT);
  assert(braft::LogStorage::destroy(uri).ok());
  assert(disk.first == 1 && disk.removals == 1);

  const std::string malformed = uri + '\0' + "junk";
  assert(!braft::LogStorage::create(malformed));
  assert(braft::LogStorage::destroy(malformed).error_code() == EINVAL);
}

void OpenLegacyLogStorage(bool registered) {
  DataDirectory directory;
  std::filesystem::create_directory(directory.Path() / "raft_meta");
  std::filesystem::create_directory(directory.Path() / "snapshot");
  Server server;
  LegacyLogDisk direct;
  static LegacyLogDisk external;
  static const TestLogStorage extension(external);
  auto& disk = registered ? external : direct;
  if (registered) {
    braft::log_storage_extension()->RegisterOrDie("test-store", &extension);
  }

  const auto options = [&](App& app) {
    auto result = directory.Options(app);
    result.initial_conf.add_peer(server.peer());
    result.log_uri = registered ? "test-store://test- disk" : "ignored://store";
    result.snapshot_uri = directory.SnapshotUri();
    result.snapshot_interval_s = 0;
    result.log_storage = registered ? nullptr : new TestLogStorage(disk);
    return result;
  };

#ifdef QUORUMKIT_BRAFT_GC
  const braft::GCOptions gc{.vgid = "custom-log_7",
                            .log_uri = "test-store://test- disk",
                            .raft_meta_uri = "local://" + (directory.Path() / "raft_meta").string(),
                            .snapshot_uri = directory.SnapshotUri()};
#endif
  if (registered) {
    App app;
    auto invalid = options(app);
    invalid.log_uri = "missing-store://test-disk";
    {
      braft::Node node("custom-log", server.peer());
      assert(node.init(invalid) == ENOTSUP);
    }

    invalid.log_uri = "test-store://unknown-disk";
    braft::Node node("custom-log", server.peer());
    assert(node.init(invalid) == EINVAL);
  }

  int64_t term;
  {
    App app;
    braft::Node node("custom-log", server.peer());
    assert(node.init(options(app)) == 0);
    if (registered) {
      App other;
      braft::Node same_route("custom-log", server.peer());
      assert(same_route.init(options(other)) == EADDRINUSE);

      braft::Node same_store("other-log", server.peer());
      const auto rc = same_store.init(options(other));
      assert(rc == EAGAIN || rc == EWOULDBLOCK);
      assert(disk.opens == 1);
#ifdef QUORUMKIT_BRAFT_GC
      assert(braft::gc_raft_data(gc) == -1 && (errno == EAGAIN || errno == EWOULDBLOCK));
      assert(disk.removals == 0);
#endif
    }

    term = app.WaitForLeader();
    assert(Submit(node, "original") == 0);
    disk.fail_append = true;
    assert(Submit(node, "failed") != 0);
    app.WaitForFailure(braft::ERROR_TYPE_LOG, EIO);
  }

  assert(disk.closes == 1);
  disk.fail_append = false;
  assert(!std::filesystem::exists(directory.Path() / "log"));
  {
    App app;
    braft::Node node("custom-log", server.peer());
    assert(node.init(options(app)) == 0);
    assert(app.WaitForLeader() > term);
    braft::UserLog log;
    assert(node.read_committed_user_log(1, &log).ok() && log.log_data().to_string() == "original");
    assert(Submit(node, "reopened") == 0);
    assert(node.read_committed_user_log(log.log_index() + 1, &log).ok() && log.log_data().to_string() == "reopened");

    Done saved;
    node.snapshot(&saved);
    assert(saved.Result() == 0);
    assert(node.read_committed_user_log(1, &log).error_code() == braft::ELOGDELETED);
    assert(Submit(node, "after snapshot") == 0);
  }
  assert(disk.closes == 2);

  {
    App recovered;
    braft::Node node("custom-log", server.peer());
    assert(node.init(options(recovered)) == 0 && recovered.restores == 1);
    assert(disk.opens == (registered ? 3U : 0U));
    (void)recovered.WaitForLeader();
    recovered.WaitForDataAndVoters({"original", "reopened", "after snapshot"}, 1);
  }

#ifdef QUORUMKIT_BRAFT_GC
  if (registered) {
    const auto meta = directory.Path() / "raft_meta";
    const auto snapshot = directory.Path() / "snapshot";
    disk.fail_remove = true;
    assert(braft::gc_raft_data(gc) == -1 && errno == EIO);
    assert(disk.removals == 1 && !disk.entries.empty());
    assert(std::filesystem::exists(meta / "raft_meta") && !std::filesystem::is_empty(snapshot));

    disk.fail_remove = false;
    assert(braft::gc_raft_data(gc) == 0);
    assert(disk.removals == 2 && disk.entries.empty() && disk.first == 1);
    assert(!std::filesystem::exists(meta) && !std::filesystem::exists(snapshot));
    assert(disk.opens == 3 && disk.closes == 3);
  }
#endif
}

void UseCallerOwnedLog() {
  DataDirectory directory;
  std::filesystem::create_directory(directory.Path() / "raft_meta");
  Server server;
  LegacyLogDisk disk;
  TestLogStorage store(disk);
  const auto options = [&](App& app) {
    auto result = directory.Options(app);
    result.initial_conf.add_peer(server.peer());
    result.log_storage = &store;
    result.node_owns_log_storage = false;
    return result;
  };

  disk.first = 0;
  {
    App app;
    braft::Node node("borrowed-log", server.peer());
    assert(node.init(options(app)) == EILSEQ);
  }
  assert(disk.closes == 0);
  disk.first = 1;

  {
    App app;
    braft::Node node("borrowed-log", server.peer());
    assert(node.init(options(app)) == 0);
    (void)app.WaitForLeader();
    assert(Submit(node, "caller owned") == 0);
  }
  assert(disk.closes == 0 && store.last_log_index() > 0);
}

void BootstrapRegisteredLog(int64_t snapshot_index) {
  DataDirectory directory;
  Server server;
  const bool snapshot = snapshot_index != 0;
  static LegacyLogDisk empty;
  static LegacyLogDisk compacted;
  static const TestLogStorage empty_extension(empty);
  static const TestLogStorage compacted_extension(compacted);
  auto& disk = snapshot ? compacted : empty;
  const auto* scheme = snapshot ? "checkpoint-store" : "bootstrap-store";
  braft::log_storage_extension()->RegisterOrDie(scheme, snapshot ? &compacted_extension : &empty_extension);

  App seed(snapshot ? std::vector<std::string>{"checkpoint"} : std::vector<std::string>{});
  auto bootstrap = OptionsForBootstrap(directory.Path(), server.peer(), seed, snapshot_index);
  bootstrap.log_uri = std::string(scheme) + "://test- disk";
  const auto meta = directory.Path() / "raft_meta";
  std::filesystem::create_directory(meta);
  if (snapshot) {
    std::filesystem::create_directory(directory.Path() / "snapshot");
  }

  disk.first = 5;
  assert(braft::bootstrap(bootstrap) == -1 && seed.closed == 0);
  assert(disk.first == 5 && disk.entries.empty() && disk.opens == 1 && disk.closes == 1);
  assert(std::filesystem::is_empty(meta));

  disk.first = 1;
  assert(braft::bootstrap(bootstrap) == 0 && seed.closed == 1);
  assert(disk.first == snapshot_index + 1 && disk.entries.size() == 1);
  const auto& entry = *disk.entries.front();
  assert(entry.type == braft::ENTRY_TYPE_CONFIGURATION && entry.id.index == snapshot_index + 1 && entry.id.term == 1);
  assert(entry.peers && *entry.peers == std::vector{server.peer()});
  assert(!std::filesystem::exists(directory.Path() / "log"));
  assert(braft::bootstrap(bootstrap) == -1 && seed.closed == 1 && disk.opens == 2 && disk.closes == 2);

  App recovered;
  braft::Node node("boot-custom-log", server.peer());
  auto options = directory.Options(recovered);
  options.log_uri = bootstrap.log_uri;
  options.snapshot_uri = bootstrap.snapshot_uri;
  options.snapshot_interval_s = 0;
  assert(node.init(options) == 0 && recovered.restores == int(snapshot));
  assert(recovered.WaitForLeader() > 1 && Submit(node, "new write") == 0);
  recovered.WaitForDataAndVoters(
      snapshot ? std::vector<std::string>{"checkpoint", "new write"} : std::vector<std::string>{"new write"}, 1);
}

void ReadLegacyConfigurationRecords() {
  braft::PeerId a;
  braft::PeerId b;
  assert(a.parse("127.0.0.1:5001:0") == 0 && b.parse("127.0.0.1:5002:0") == 0);

  scoped_refptr<braft::LogEntry> original = new braft::LogEntry;
  original->type = braft::ENTRY_TYPE_CONFIGURATION;
  original->peers = new std::vector<braft::PeerId>{a, b};
  original->old_peers = new std::vector<braft::PeerId>{a};
  butil::IOBuf bytes;
  assert(braft::serialize_configuration_meta(original.get(), bytes).ok());

  scoped_refptr<braft::LogEntry> joint = new braft::LogEntry;
  joint->type = braft::ENTRY_TYPE_CONFIGURATION;
  joint->id = braft::LogId(3, 2);
  assert(braft::parse_configuration_meta(bytes, joint.get()).ok());
  assert(*joint->peers == *original->peers && *joint->old_peers == *original->old_peers);
  assert(!braft::parse_configuration_meta({}, joint.get()).ok());
  assert(*joint->peers == *original->peers && *joint->old_peers == *original->old_peers);

  braft::ConfigurationManager history;
  braft::ConfigurationEntry snapshot;
  snapshot.id = braft::LogId(1, 1);
  snapshot.conf.add_peer(a);
  history.set_snapshot(snapshot);
  braft::ConfigurationEntry entry(*joint);
  assert(history.add(entry) == 0 && history.add(entry) == -1);
  assert(!history.last_configuration().stable());

  braft::ConfigurationEntry found;
  history.get(2, &found);
  assert(found.id == snapshot.id && found.stable());
  history.get(3, &found);
  assert(found.id == entry.id && found.conf.contains(b) && !found.stable());

  history.truncate_suffix(2);
  assert(history.last_configuration().id == snapshot.id);
  assert(history.add(entry) == 0);
  history.set_snapshot(entry);
  history.truncate_prefix(4);
  assert(history.last_configuration().id == entry.id);
}
#endif

enum class SnapshotCatchUp { kLocal, kRegistered, kStopSender, kFileSystem, kSyncFailure };

void CatchUpFromSnapshot(SnapshotCatchUp scenario) {
  const bool registered = scenario != SnapshotCatchUp::kLocal;
  const bool stop_sender = scenario == SnapshotCatchUp::kStopSender;
  DataDirectory leader_directory;
  DataDirectory learner_directory;
  Server leader_server;
  Server learner_server;
  App leader_app;
  App learner_app;
  scoped_refptr<TestThrottle> send = new TestThrottle(true);
  // A throttled download can wait longer than an election timeout.
  scoped_refptr<TestThrottle> receive = new TestThrottle(false, 700);
  scoped_refptr<braft::SnapshotThrottle> send_policy = send.get();
  scoped_refptr<braft::SnapshotThrottle> receive_policy = receive.get();
  braft::Node leader("catchup", leader_server.peer());
  braft::Node learner("catchup", learner_server.peer());

  static SnapshotDisk disk;
  static const TestSnapshotStorage extension(disk);
  if (registered) {
    [[maybe_unused]] static const bool installed = [] {
      braft::snapshot_storage_extension()->RegisterOrDie("catchup-snapshot", &extension);
      return true;
    }();
  }

  auto options = leader_directory.Options(leader_app);
  options.initial_conf.add_peer(leader_server.peer());
  options.snapshot_uri = leader_directory.SnapshotUri();
  bool registered_sender = false;
  std::string checkpoint = "checkpoint";
#if defined(QUORUMKIT_BRAFT_SNAPSHOT_META_TABLE) && defined(QUORUMKIT_BRAFT_FILE_READER)
  scoped_refptr<SnapshotFileSystem> send_fs;
  scoped_refptr<braft::FileSystemAdaptor> send_adaptor;
#endif
#ifdef QUORUMKIT_BRAFT_SNAPSHOT_META_TABLE
  if (registered) {
    const auto address = butil::endpoint2str(leader_server.peer().addr);
    std::filesystem::create_directory(leader_directory.Path() / "log");
    std::filesystem::create_directory(leader_directory.Path() / "raft_meta");
    options.snapshot_uri =
        "catchup-snapshot://" + std::string(address.c_str()) + "|" + (leader_directory.Path() / "snapshot").string();
    registered_sender = true;
#ifdef QUORUMKIT_BRAFT_FILE_READER
    if (scenario == SnapshotCatchUp::kFileSystem) {
      send_fs = new SnapshotFileSystem(false);
      send_adaptor = send_fs.get();
      options.snapshot_file_system_adaptor = &send_adaptor;
      options.snapshot_uri = "catchup-snapshot://fs|" + (leader_directory.Path() / "snapshot").string();
      registered_sender = false;
      checkpoint.append(26, 'x');
    }
#endif
  }
#endif
  options.snapshot_interval_s = 0;
  options.snapshot_throttle = &send_policy;
  options.catchup_timeout_ms = 4000;
  assert(leader.init(options) == 0);
#if defined(QUORUMKIT_BRAFT_SNAPSHOT_META_TABLE) && defined(QUORUMKIT_BRAFT_FILE_READER)
  send_adaptor = nullptr;
#endif
  (void)leader_app.WaitForLeader();
  assert(Submit(leader, checkpoint.c_str()) == 0);

  Done saved;
  leader.snapshot(&saved);
  assert(saved.Result() == 0);
  assert(Submit(leader, "suffix") == 0);

  std::promise<void> restoring;
  auto entered = restoring.get_future();
  std::promise<void> finish_restore;
  auto release = finish_restore.get_future();
  learner_app.on_restore = [&] {
    braft::NodeStatus status;
    leader.get_status(&status);
    assert(status.stable_followers.empty() && status.unstable_followers.size() == 1);
    const auto& replication = status.unstable_followers.at(learner_server.peer());
    assert(replication.valid && replication.installing_snapshot && replication.flying_append_entries_size == 0);
    if (stop_sender) {
      restoring.set_value();
      assert(release.wait_for(kWait) == std::future_status::ready);
    }
  };

#if defined(QUORUMKIT_BRAFT_SNAPSHOT_META_TABLE) && defined(QUORUMKIT_BRAFT_FILE_SYSTEM)
  scoped_refptr<SnapshotFileSystem> custom_fs;
  scoped_refptr<braft::FileSystemAdaptor> fs;
#endif
  options = learner_directory.Options(learner_app);
  if (registered) {
    std::filesystem::create_directory(learner_directory.Path() / "log");
    std::filesystem::create_directory(learner_directory.Path() / "raft_meta");
    const auto directory = (learner_directory.Path() / "snapshot").string();
    options.snapshot_uri = "catchup-snapshot://" + directory;
#if defined(QUORUMKIT_BRAFT_SNAPSHOT_META_TABLE) && defined(QUORUMKIT_BRAFT_FILE_SYSTEM)
    if (scenario == SnapshotCatchUp::kFileSystem || scenario == SnapshotCatchUp::kSyncFailure) {
      custom_fs = new SnapshotFileSystem(scenario == SnapshotCatchUp::kSyncFailure);
      fs = custom_fs.get();
      options.snapshot_file_system_adaptor = &fs;
      options.snapshot_uri = "catchup-snapshot://fs|" + directory;
    }
#endif
  } else {
    options.snapshot_uri = learner_directory.SnapshotUri();
  }

  options.snapshot_interval_s = 0;
  options.snapshot_throttle = &receive_policy;
  assert(learner.init(options) == 0);
  send_policy = nullptr;
  receive_policy = nullptr;
#if defined(QUORUMKIT_BRAFT_SNAPSHOT_META_TABLE) && defined(QUORUMKIT_BRAFT_FILE_SYSTEM)
  fs = nullptr;
#endif

  Done added;
  leader.add_peer(learner_server.peer(), &added);
#if defined(QUORUMKIT_BRAFT_SNAPSHOT_META_TABLE) && defined(QUORUMKIT_BRAFT_FILE_SYSTEM)
  if (scenario == SnapshotCatchUp::kSyncFailure) {
    learner_app.WaitForFailure(braft::ERROR_TYPE_LOG, EIO);
    learner.shutdown(nullptr);
    learner.join();
    assert(learner_app.restores == 0);
    assert(custom_fs->opens == 1 && custom_fs->syncs == 1 && custom_fs->closes == 1);
    assert(std::filesystem::is_empty(learner_directory.Path() / "snapshot"));
    assert(std::filesystem::is_empty(learner_directory.Path() / "log.snapshot-stage"));

    std::error_code ec;
    auto log = quorumkit::braft::SegmentLog::Open(learner_directory.Path() / "log", {}, ec);
    assert(log && !ec && log->FirstIndex() == 1 && log->LastIndex() == 0);
    std::vector<braft::PeerId> voters;
    assert(leader.list_peers(&voters).ok() && voters == std::vector{leader_server.peer()});
    leader.shutdown(nullptr);
    leader.join();
    assert(added.Result() == braft::ENODESHUTDOWN);
    return;
  }
#endif
  if (stop_sender) {
    assert(registered_sender && entered.wait_for(kWait) == std::future_status::ready);
    leader.shutdown(nullptr);
    leader.join();
    std::unique_ptr<braft::SnapshotStorage> reopened(braft::SnapshotStorage::create(leader_directory.SnapshotUri()));
    assert(reopened);
    const auto opened = reopened->init();
    finish_restore.set_value();
    learner.shutdown(nullptr);
    learner.join();
    assert(opened == 0 && "snapshot reader still owns the stopped sender's store");
    assert(added.Result() == braft::ENODESHUTDOWN);
    return;
  }

  const auto error = added.Result();
  if (error != 0) {
    braft::NodeStatus primary;
    braft::NodeStatus replica;
    leader.get_status(&primary);
    learner.get_status(&replica);
    std::cerr << "Snapshot catch-up failed: " << error << ", leader " << primary.peer_id << " term " << primary.term
              << " tip " << primary.last_index << ", learner " << replica.peer_id << " term " << replica.term << " tip "
              << replica.last_index << ", restores " << learner_app.restores.load() << ", registered " << registered
              << ", send attempts " << send->attempts << ", receive attempts " << receive->attempts
              << ", receive reservations " << receive->reservations << '\n';
  }

  assert(error == 0);
  learner_app.WaitForDataAndVoters({checkpoint, "suffix"}, 2);
  assert(learner_app.restores == 1);
  assert(learner_app.RestoredVoters() == std::vector{leader_server.peer()});
#if defined(QUORUMKIT_BRAFT_SNAPSHOT_META_TABLE) && defined(QUORUMKIT_BRAFT_FILE_SYSTEM)
  assert(!custom_fs || (custom_fs->opens == 1 && custom_fs->syncs == 1 && custom_fs->closes == 1));
#endif
  for (const auto* throttle : {send.get(), receive.get()}) {
    assert(throttle->attempts >= 2 && throttle->active == 0);
  }
  assert(receive->reservations >= 2 && send->reservations >= 2);

  assert(Submit(leader, "following") == 0);
  learner_app.WaitForDataAndVoters({checkpoint, "suffix", "following"}, 2);
#if defined(QUORUMKIT_BRAFT_SNAPSHOT_META_TABLE) && defined(QUORUMKIT_BRAFT_FILE_READER)
  if (send_fs) {
    leader.shutdown(nullptr);
    leader.join();
    if (send_fs->images_opened == 0 || send_fs->images_opened != send_fs->images_closed || send_fs->read_opens == 0 ||
        send_fs->read_opens != send_fs->closes || send_fs->reads <= 1) {
      std::cerr << "Snapshot export left " << send_fs->images_opened << " open and " << send_fs->images_closed
                << " closed images, " << send_fs->read_opens << " opens, " << send_fs->closes << " closes and "
                << send_fs->reads << " reads\n";
      std::abort();
    }
  }
#endif
}
#endif

}  // namespace

int main(int argc, char** argv) {
#ifdef QUORUMKIT_BRAFT_MERGED_META
  if (argc == 2 && std::string_view(argv[1]) == "bootstrap-shared-meta") {
    BootstrapSharedMetadata();
    return 0;
  }
#endif

  if ((argc == 5 || argc == 6) && std::string_view(argv[1]) == "bootstrap-fixture") {
    App seed({"checkpoint"});
    auto options = OptionsForBootstrap(argv[2], braft::PeerId(argv[3]), seed, std::stoll(argv[4]));
    if (argc == 6) {
      options.raft_meta_uri = argv[5];
    }

    return braft::bootstrap(options) == 0 ? 0 : 1;
  }

#if defined(QUORUMKIT_BRAFT_SNAPSHOT_META_TABLE) && defined(QUORUMKIT_BRAFT_FILE_SYSTEM)
  if (argc == 2 && std::string_view(argv[1]) == "snapshot-filesystem") {
    CatchUpFromSnapshot(SnapshotCatchUp::kFileSystem);
    CatchUpFromSnapshot(SnapshotCatchUp::kSyncFailure);
    return 0;
  }
#endif

#ifdef QUORUMKIT_BRAFT_SNAPSHOT_META_TABLE
  if (argc == 2 && std::string_view(argv[1]) == "stop-snapshot-sender") {
    CatchUpFromSnapshot(SnapshotCatchUp::kStopSender);
    return 0;
  }

  if (argc == 6 && std::string_view(argv[1]) == "round-trip-snapshot-fixture") {
    Server server;
    braft::LocalSnapshotStorage storage(argv[2]);
    storage.set_server_addr(server.peer().addr);
    assert(storage.init() == 0);

    auto* reader = storage.copy_from(argv[3]);
    assert(reader);
#ifdef QUORUMKIT_BRAFT_FILE_COPIER
    braft::RemoteFileCopier copier;
    assert(copier.init(argv[3], nullptr, nullptr) == 0);
    butil::IOBuf fetched;
    assert(copier.copy_to_iobuf("nested/state", &fetched, nullptr) == 0);
    std::ifstream input(std::filesystem::path(reader->get_path()) / "nested/state", std::ios::binary);
    const std::string staged{std::istreambuf_iterator<char>(input), {}};
    assert(!staged.empty() && fetched.to_string() == staged);
#endif

    const auto uri = reader->generate_uri_for_copy();
    assert(!uri.empty());
    quorumkit::braft::test::RunChild(argv[4], {"copy-snapshot-fixture", argv[5], uri});
    assert(storage.close(reader) == 0);
    return 0;
  }
#endif

#ifdef QUORUMKIT_BRAFT_CPP_SNAPSHOTS
  if (argc == 2 && std::string_view(argv[1]) == "snapshot-catchup-local") {
    CatchUpFromSnapshot(SnapshotCatchUp::kLocal);
    return 0;
  }

  if (argc == 4 && std::string_view(argv[1]) == "copy-snapshot-fixture") {
    std::unique_ptr<braft::SnapshotStorage> storage(braft::SnapshotStorage::create(argv[2]));
    assert(storage && storage->init() == 0);
    auto* reader = storage->copy_from(argv[3]);
    assert(reader && storage->close(reader) == 0);
    return 0;
  }
#endif

  assert(argc == 1);
  CreateLocalMetadata();
#ifndef QUORUMKIT_BRAFT_LOG_ENTRIES
  assert(!braft::LogStorage::create("local://unused") && errno == EOPNOTSUPP);
  assert(braft::LogStorage::destroy("local://unused").error_code() == EOPNOTSUPP);
#endif
#ifdef QUORUMKIT_BRAFT_MERGED_META
  CreateMergedMetadata();
  CreateMixedMetadata();
#endif
  ParseConfiguration<braft::PeerId>();
  ExpireCatchupForOfflinePeer();
  ChangeAndTransfer();
#ifdef QUORUMKIT_BRAFT_GC
  RemoveLocalData();
#endif
  StopOnApplyFailure();
  ReportApplyingIndex();
  PrepareAndShutdownWithTheStoreLocked();
  OpenSeparateLocalStores();
  CheckElectionFlags();
  CheckLogFlags();
  RejectWitness<braft::NodeOptions, braft::PeerId>();
  RejectLeaderLease();
  RequestElection();
  BootstrapReplica(0);
  BootstrapRegisteredMetadata(0);
  CreateRegisteredMetadata();
  CreateRegisteredSnapshots();
#ifdef QUORUMKIT_BRAFT_CPP_SNAPSHOTS
  CreateLocalSnapshots();
#else
  assert(!braft::SnapshotStorage::create("local://unused") && errno == EOPNOTSUPP);
  assert(braft::SnapshotStorage::destroy("local://unused").error_code() == EOPNOTSUPP);
#endif
#ifdef QUORUMKIT_BRAFT_GC
  RemoveRegisteredSnapshots();
#endif
  OpenRegisteredMetadata();
#ifdef QUORUMKIT_BRAFT_MERGED_META
  OpenMergedMetadata();
  BootstrapSharedMetadata();
#ifdef QUORUMKIT_BRAFT_GC
  RemoveMergedMetadata(false);
  RemoveMergedMetadata(true);
#endif
#endif
#ifdef QUORUMKIT_BRAFT_CPP_SNAPSHOTS
  BootstrapReplica(42);
  BootstrapRegisteredMetadata(42);
  FailBootstrapSnapshot();
  BootstrapRegisteredSnapshot();
  CaptureAndReopen(false);
  CaptureAndReopen(true);
  SkipSnapshotsBelowMinimumGap();
  LimitSnapshotThroughput();
#ifdef QUORUMKIT_BRAFT_LOG_ENTRIES
  ReadLegacyConfigurationRecords();
  CreateLocalLog();
  CreateRegisteredLog();
  OpenLegacyLogStorage(false);
  OpenLegacyLogStorage(true);
  UseCallerOwnedLog();
  BootstrapRegisteredLog(0);
  BootstrapRegisteredLog(42);
#endif
  CatchUpFromSnapshot(SnapshotCatchUp::kLocal);
  CatchUpFromSnapshot(SnapshotCatchUp::kRegistered);
#ifdef QUORUMKIT_BRAFT_SNAPSHOT_META_TABLE
  CatchUpFromSnapshot(SnapshotCatchUp::kStopSender);
#endif
#endif
}
