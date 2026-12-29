#pragma once

#include <braft/raft.h>
#include <butil/fd_guard.h>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <future>
#include <stdexcept>
#include <string>
#include <vector>

namespace quorumkit::braft::test {

// A new voter has no snapshot. Can it find its own name after a power cut?
// Run the same calls in two processes, each linked to either Node library.
class FirstVoter : public ::braft::StateMachine {
 public:
  void on_leader_start(int64_t term) override { elected_.set_value(term); }

  void on_apply(::braft::Iterator& entries) override {
    for (; entries.valid(); entries.next()) {
      records_.push_back(entries.data().to_string());
      if (records_.back() == target_) {
        applied_.set_value(records_);
      }
    }
  }

  void Run(const std::filesystem::path& root, const ::braft::PeerId& peer, bool fresh) {
    target_ = fresh ? "before" : "after";
    ::braft::NodeOptions options;
    options.fsm = this;
    options.log_uri = "local://" + (root / "log").string();
    options.raft_meta_uri = "local://" + (root / "raft_meta").string();
    options.election_timeout_ms = 300;
    if (fresh) {
      options.initial_conf.add_peer(peer);
    }

    Catchup change;
    ::braft::Node node("first", peer);
    if (node.init(options) != 0) {
      throw std::runtime_error("open first voter");
    }

    auto election = elected_.get_future();
    Wait(election, "elect first voter");
    butil::IOBuf data;
    data.append(target_);
    ::braft::Task task;
    task.data = &data;
    task.expected_term = election.get();
    node.apply(task);

    auto result = applied_.get_future();
    Wait(result, "apply first write");
    if (fresh) {
      // Skip shutdown, join and all storage destructors.
      std::_Exit(0);
    }

    // Hold the port open. The learner never answers its first append.
    auto offline = peer.addr;
    offline.port = 0;
    const butil::fd_guard socket(butil::tcp_listen(offline));
    if (socket < 0 || butil::get_local_side(socket, &offline) != 0) {
      throw std::runtime_error("reserve learner port");
    }

    auto outcome = change.code.get_future();
    node.add_peer(::braft::PeerId(offline), &change);
    Wait(outcome, "wait for stalled learner");
    node.shutdown(nullptr);
    node.join();

    if (outcome.get() != ::braft::ECATCHUP) {
      throw std::runtime_error("wrong catch-up error");
    }

    if (result.get() != std::vector<std::string>{"before", "after"}) {
      throw std::runtime_error("wrong log after restart");
    }
  }

 private:
  struct Catchup : ::braft::Closure {
    std::promise<int> code;

    void Run() override { code.set_value(status().error_code()); }
  };

  template <typename T>
  static void Wait(std::future<T>& future, const char* action) {
    if (future.wait_for(std::chrono::seconds(10)) != std::future_status::ready) {
      throw std::runtime_error(action);
    }
  }

  std::string target_;
  std::vector<std::string> records_;
  std::promise<int64_t> elected_;
  std::promise<std::vector<std::string>> applied_;
};

}  // namespace quorumkit::braft::test
