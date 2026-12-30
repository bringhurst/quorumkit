#pragma once

#include <braft/raft.h>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace quorumkit::braft::test {

// Run the same application against either Node library. Fail or pause
// the correction after commit, then give the log to a fresh process.
class CallbackVoter final : public ::braft::StateMachine {
 public:
  void on_leader_start(int64_t term) override { elected_.set_value(term); }

  void on_apply(::braft::Iterator& entries) override {
    for (; entries.valid(); entries.next()) {
      const auto bytes = entries.data().to_string();
      auto* done = entries.done();
      if (bytes == "Steve") {
        index_ = entries.index();
        term_ = entries.term();
        if (mode_ == "fail") {
          // Rollback gives the closure back to the node. The committed
          // command stays in the log for the next process to apply.
          entries.set_error_and_rollback(1);
          return;
        }

        if (mode_ == "drain") {
          entered_.set_value();
          if (release_.get_future().wait_for(kWait) != std::future_status::ready) {
            std::abort();
          }
        }
      }

      applied_.push_back(bytes);
      if (done) {
        done->Run();
      }

      if (bytes == "Steve") {
        corrected_ = true;
      }
    }
  }

  void on_error(const ::braft::Error& error) override {
    failed_.set_value(error.type() == ::braft::ERROR_TYPE_STATE_MACHINE &&
                      error.status().error_code() == ::braft::ESTATEMACHINE);
  }

  void on_shutdown() override {
    // Record the ordering in the callback itself. Checking only after
    // join would miss an early shutdown followed by a late completion.
    if (mode_ == "drain" && !corrected_) {
      std::abort();
    }

    closed_ = true;
  }

  void Run(const std::filesystem::path& root, const ::braft::PeerId& peer, std::string_view mode) {
    Check(mode == "reopen" || mode == "drain" || mode == "fail", "unknown callback scenario");
    mode_ = mode;

    ::braft::NodeOptions options;
    options.fsm = this;
    options.log_uri = "local://" + (root / "log").string();
    options.raft_meta_uri = "local://" + (root / "raft_meta").string();
    options.election_timeout_ms = 300;
    if (mode != "reopen") {
      options.initial_conf.add_peer(peer);
    }

    // Keep all three owners alive until both the worker and the shutdown
    // callback are done. Stock braft can run the latter on another thread.
    Completion first, change, stopped;
    ::braft::Node node("registry", peer);
    Check(node.init(options) == 0, "open callback voter");
    const auto term = Wait(elected_, "elect callback voter");
    if (mode == "reopen") {
      Submit(node, term, "checked", first);
      Check(Wait(first.code, "apply after reopen") == 0, "reopened voter refused a write");
      node.shutdown(&stopped);
    } else {
      Submit(node, term, "Dave", first);
      Check(Wait(first.code, "apply inspector name") == 0, "first write failed");
      Submit(node, term, "Steve", change);

      if (mode == "drain") {
        Wait(entered_, "enter correction callback");
        node.shutdown(&stopped);
        Check(!closed_ && !stopped.called && !change.called, "shutdown passed an active callback");
        release_.set_value();
        Check(Wait(change.code, "drain correction") == 0, "lost the committed correction at shutdown");
      } else {
        Check(Wait(change.code, "reject correction") == ::braft::ESTATEMACHINE, "wrong apply failure");
        Check(Wait(failed_, "report application failure"), "wrong application error");
        node.shutdown(&stopped);
      }
    }

    node.join();
    Check(Wait(stopped.code, "finish shutdown") == 0 && closed_, "missing shutdown callback");
    CheckLog(root);
  }

 private:
  static constexpr auto kWait = std::chrono::seconds(10);

  struct Completion : ::braft::Closure {
    std::promise<int> code;
    std::atomic<bool> called = false;

    void Run() override {
      called = true;
      code.set_value(status().error_code());
    }
  };

  static void Check(bool ok, const char* message) {
    if (!ok) {
      throw std::runtime_error(message);
    }
  }

  template <typename T>
  static T Wait(std::promise<T>& result, const char* message) {
    auto future = result.get_future();
    Check(future.wait_for(kWait) == std::future_status::ready, message);
    return future.get();
  }

  static void Submit(::braft::Node& node, int64_t term, const std::string& text, Completion& done) {
    butil::IOBuf data;
    data.append(text);
    ::braft::Task task;
    task.expected_term = term;
    task.data = &data;
    task.done = &done;
    node.apply(task);
  }

  void CheckLog(const std::filesystem::path& root) const {
    using Names = std::vector<std::string>;
    const auto observed = root / "attempt";
    Check(index_ > 0 && term_ > 0, "missing correction position");
    if (mode_ == "reopen") {
      // The first process recorded the position separately from the log.
      // Check that the same log entry corrects the name after restart.
      int64_t index, term;
      std::ifstream input(observed);
      Check((input >> index >> term) && index == index_ && term == term_, "correction changed position");
      Check(applied_ == Names{"Dave", "Steve", "checked"}, "wrong records after restart");
      return;
    }

    const Names expected = mode_ == "fail" ? Names{"Dave"} : Names{"Dave", "Steve"};
    Check(applied_ == expected, "wrong records before restart");
    std::ofstream output(observed);
    output << index_ << ' ' << term_ << '\n';
    output.close();
    Check(output.good(), "save correction position");
  }

  std::string_view mode_;
  std::promise<int64_t> elected_;
  std::promise<void> entered_, release_;
  std::promise<bool> failed_;
  std::atomic<bool> corrected_ = false;
  std::atomic<bool> closed_ = false;
  int64_t index_ = 0;
  int64_t term_ = 0;
  std::vector<std::string> applied_;
};

}  // namespace quorumkit::braft::test
