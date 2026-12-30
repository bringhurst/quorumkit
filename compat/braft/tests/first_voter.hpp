#pragma once

#include <braft/raft.h>
#include <butil/fd_guard.h>

#include <cstdlib>
#include <filesystem>
#include <future>
#include <stdexcept>
#include <string>
#include <vector>

#include "node_case.hpp"

namespace quorumkit::braft::test {

// A new voter has no snapshot. Can it find its own name after a power cut?
// Run the same calls in two processes, each linked to either Node library.
class FirstVoter final : public NodeCase {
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

    auto options = Options(root);
    if (fresh) {
      options.initial_conf.add_peer(peer);
    }

    Completion change;
    ::braft::Node node("first", peer);
    if (node.init(options) != 0) {
      throw std::runtime_error("open first voter");
    }

    const auto term = Wait(elected_, "elect first voter");

    butil::IOBuf data;
    data.append(target_);
    ::braft::Task task;
    task.data = &data;
    task.expected_term = term;
    node.apply(task);

    const auto result = Wait(applied_, "apply first write");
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

    node.add_peer(::braft::PeerId(offline), &change);
    const auto outcome = Wait(change.code, "wait for stalled learner");
    node.shutdown(nullptr);
    node.join();

    if (outcome != ::braft::ECATCHUP) {
      throw std::runtime_error("wrong catch-up error");
    }

    if (result != std::vector<std::string>{"before", "after"}) {
      throw std::runtime_error("wrong log after restart");
    }
  }

 private:
  std::string target_;
  std::vector<std::string> records_;
  std::promise<int64_t> elected_;
  std::promise<std::vector<std::string>> applied_;
};

}  // namespace quorumkit::braft::test
