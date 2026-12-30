#pragma once

#include <braft/raft.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <future>
#include <stdexcept>
#include <string>

namespace quorumkit::braft::test {

// Use only the stock Node API here. Each test runs in two binaries that
// link different implementations of the same calls.
class NodeCase : public ::braft::StateMachine {
 protected:
  static constexpr auto kWait = std::chrono::seconds(10);

  ::braft::NodeOptions Options(const std::filesystem::path& root) {
    ::braft::NodeOptions options;
    options.fsm = this;
    options.log_uri = "local://" + (root / "log").string();
    options.raft_meta_uri = "local://" + (root / "raft_meta").string();
    options.election_timeout_ms = 300;
    return options;
  }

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
};

}  // namespace quorumkit::braft::test
