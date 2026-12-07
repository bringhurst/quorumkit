#include <braft/raft.h>
#include <brpc/server.h>
#include <butil/fd_guard.h>

#include <cassert>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <future>
#include <mutex>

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
    options.disable_cli = true;
    options.log_uri = "local://" + (path_ / "log").string();
    options.raft_meta_uri = "local://" + (path_ / "raft_meta").string();
    options.election_timeout_ms = 300;
    return options;
  }

 private:
  std::filesystem::path path_;
};

class Server {
 public:
  Server() {
    assert(butil::str2endpoint("127.0.0.1:0", &address_) == 0);
    {
      const butil::fd_guard socket(butil::tcp_listen(address_));
      assert(socket >= 0 && butil::get_local_side(socket, &address_) == 0);
    }

    assert(braft::add_service(&server_, address_) == 0);
    brpc::ServerOptions options;
    options.has_builtin_services = false;
    assert(server_.Start(address_, &options) == 0);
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

class App final : public braft::StateMachine {
 public:
  void on_apply(braft::Iterator& records) override {
    for (; records.valid(); records.next()) {
      const auto bytes = records.data().to_string();
      if (bytes == "fail") {
        records.set_error_and_rollback(1);
        return;
      }

      {
        std::scoped_lock lock(mutex_);
        data_.push_back(bytes);
        ready_.notify_all();
      }

      if (auto* done = records.done()) {
        assert(dynamic_cast<Done*>(done));
        done->Run();
      }
    }
  }

  void on_configuration_committed(const braft::Configuration& voters, int64_t index) override {
    assert(index > 0);
    std::scoped_lock lock(mutex_);
    voters_ = voters.size();
    ready_.notify_all();
  }

  void on_leader_start(int64_t term) override {
    std::scoped_lock lock(mutex_);
    term_ = term;
    ready_.notify_all();
  }

  void on_shutdown() override { ++closed; }

  void on_error(const braft::Error& error) override {
    assert(error.type() == braft::ERROR_TYPE_STATE_MACHINE);
    failed_.set_value(error.status().error_code());
  }

  void WaitForFailure() {
    auto future = failed_.get_future();
    assert(future.wait_for(kWait) == std::future_status::ready && future.get() == braft::ESTATEMACHINE);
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

  int closed = 0;

 private:
  std::mutex mutex_;
  std::condition_variable ready_;
  std::vector<std::string> data_;
  std::size_t voters_ = 0;
  int64_t term_ = 0;
  std::promise<int> failed_;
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
  assert(Submit(leader, "stale", term + 1) == EPERM);
  assert(Submit(leader, "first") == 0);

  braft::UserLog log;
  assert(leader.read_committed_user_log(1, &log).ok() && log.log_data().to_string() == "first");
  assert(leader.read_committed_user_log(log.log_index() + 1, &log).error_code() == braft::ENOMOREUSERLOG);

  Done change;
  leader.change_peers(options.initial_conf, &change);
  assert(change.Result() == 0);

  Done add;
  leader.add_peer(second_server.peer(), &add);
  assert(add.Result() == 0);
  auto voters = options.initial_conf;
  voters.add_peer(second_server.peer());
  std::vector<braft::PeerId> listed;
  assert(leader.list_peers(&listed).ok() && voters.equals(listed));
  second.WaitForDataAndVoters({"first"}, 2);

  assert(leader.transfer_leadership_to(second_server.peer()) == 0);
  assert(second.WaitForLeader() > term);
  assert(Submit(learner, "second") == 0);
  first.WaitForDataAndVoters({"first", "second"}, 2);
  second.WaitForDataAndVoters({"first", "second"}, 2);

  Done remove;
  learner.remove_peer(first_server.peer(), &remove);
  assert(remove.Result() == 0);
  assert(learner.list_peers(&listed).ok() && listed == std::vector{second_server.peer()});

  Done remove_last;
  learner.remove_peer(second_server.peer(), &remove_last);
  assert(remove_last.Result() == EINVAL);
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

}  // namespace

int main() {
  ChangeAndTransfer();
  StopOnApplyFailure();
}
