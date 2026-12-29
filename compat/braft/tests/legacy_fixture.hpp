#ifndef QUORUMKIT_BRAFT_TESTS_LEGACY_FIXTURE_HPP
#define QUORUMKIT_BRAFT_TESTS_LEGACY_FIXTURE_HPP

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
#include "quorumkit/braft/node_services.hpp"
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

namespace legacy_test {

using namespace std::chrono_literals;
inline constexpr auto kWait = 10s;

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
  explicit Server(const std::function<void(butil::EndPoint)>& before_first_listen = {}, butil::EndPoint fixed = {}) {
    brpc::ServerOptions options;
    options.has_builtin_services = false;
    for (int attempt = 0; attempt < 8; ++attempt) {
      address_ = fixed;
      if (!address_.port) {
        assert(butil::str2endpoint("127.0.0.1:0", &address_) == 0);
        const butil::fd_guard socket(butil::tcp_listen(address_));
        assert(socket >= 0 && butil::get_local_side(socket, &address_) == 0);
      }

      const auto allow_loopback = [](auto, const auto& from) { return from.remote_ip == "127.0.0.1"; };
      assert(!quorumkit::braft::AttachNodeServices(server_, address_, {.listen = {}, .authorize = allow_loopback}));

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

inline int Submit(braft::Node& node, const char* bytes, int64_t term = -1) {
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

inline braft::BootstrapOptions OptionsForBootstrap(const std::filesystem::path& root, const braft::PeerId& peer,
                                                   App& app, int64_t snapshot_index) {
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

// legacy_metadata.cpp
void CreateLocalMetadata();
void CreateRegisteredMetadata();
void OpenRegisteredMetadata();
void BootstrapRegisteredMetadata(int64_t snapshot_index);
#ifdef QUORUMKIT_BRAFT_MERGED_META
void CreateMergedMetadata();
void CreateMixedMetadata();
void OpenMergedMetadata();
void BootstrapSharedMetadata();
#ifdef QUORUMKIT_BRAFT_GC
void RemoveMergedMetadata(bool mixed);
#endif
#endif

// legacy_snapshots.cpp
void CreateRegisteredSnapshots();
#ifdef QUORUMKIT_BRAFT_GC
void RemoveRegisteredSnapshots();
#endif
#ifdef QUORUMKIT_BRAFT_CPP_SNAPSHOTS
enum class SnapshotCatchUp { kLocal, kRegistered, kStopSender, kFileSystem, kSyncFailure };
void CreateLocalSnapshots();
void FailBootstrapSnapshot();
void BootstrapRegisteredSnapshot();
void SkipSnapshotsBelowMinimumGap();
void CaptureAndReopen(bool separate);
void LimitSnapshotThroughput();
void CatchUpFromSnapshot(SnapshotCatchUp scenario);
#endif

// legacy_log.cpp
#ifdef QUORUMKIT_BRAFT_LOG_ENTRIES
void CreateLocalLog();
void CreateRegisteredLog();
void OpenLegacyLogStorage(bool registered);
void UseCallerOwnedLog();
void BootstrapRegisteredLog(int64_t snapshot_index);
void ReadLegacyConfigurationRecords();
#endif

}  // namespace legacy_test

#endif
