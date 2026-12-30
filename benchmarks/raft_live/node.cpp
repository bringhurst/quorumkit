// Compile this caller twice. Only listener registration and stock sync
// flags differ. Both applications use the public braft Node calls.
#include <braft/raft.h>
#include <brpc/server.h>
#include <butil/fd_guard.h>
#include <gflags/gflags.h>

#include <memory>
#include <stdexcept>
#include <vector>

#include "trial.hpp"

#ifdef QUORUMKIT_NODE_SHIM
#include "quorumkit/braft/node_services.hpp"
#endif

namespace registry {
namespace {

class Listener {
 public:
  Listener() {
    brpc::ServerOptions options;
    options.has_builtin_services = false;

    // Both implementations register the voter before binding the port.
    // Retry with a fresh port if another listener won the race.
    for (int attempt = 0; attempt < 8; ++attempt) {
      butil::EndPoint address;
      if (butil::str2endpoint("127.0.0.1:0", &address) != 0) {
        throw std::runtime_error("invalid loopback address");
      }

      {
        const butil::fd_guard probe(butil::tcp_listen(address));
        if (probe < 0 || butil::get_local_side(probe, &address) != 0) {
          throw std::runtime_error("cannot reserve a loopback port");
        }
      }

#ifdef QUORUMKIT_NODE_SHIM
      const auto local = [](auto, const auto& caller) { return caller.remote_ip == "127.0.0.1"; };
      if (quorumkit::braft::AttachNodeServices(server_, address, {.listen = {}, .authorize = local})) {
        throw std::runtime_error("cannot register the Node services");
      }
#else
      if (braft::add_service(&server_, address) != 0) {
        throw std::runtime_error("cannot register the stock services");
      }
#endif

      if (server_.Start(address, &options) == 0) {
        peer = braft::PeerId(address, 7);
        return;
      }

      server_.ClearServices();
    }

    throw std::runtime_error("cannot bind the brpc listener");
  }

  ~Listener() {
    server_.Stop(0);
    server_.Join();
  }

  braft::PeerId peer;

 private:
  brpc::Server server_;
};

// Node can refuse a task before the state machine sees it. The closure
// belongs to the task until that refusal or the application callback.
class Completion final : public braft::Closure {
 public:
  explicit Completion(Trial& trial) : trial_(trial) {}

  void Run() override {
    std::unique_ptr<Completion> owner(this);
    if (!status().ok()) {
      trial_.Reject();
    }
  }

 private:
  Trial& trial_;
};

class Office final : public braft::StateMachine {
 public:
  Office(Trial& trial, std::size_t voter, const std::vector<braft::PeerId>& peers)
      : trial_(trial), voter_(voter), node_("registry", peers[voter]) {
    const auto path = trial.Directory(voter);
    braft::NodeOptions options;
    options.fsm = this;
    options.initial_conf = braft::Configuration(peers);
    options.log_uri = "local://" + (path / "log").string();
    options.raft_meta_uri = "local://" + (path / "raft_meta").string();
    options.election_timeout_ms = voter ? 5000 : 500;
    options.disable_cli = true;
    if (node_.init(options) != 0) {
      throw std::runtime_error("cannot start the voter");
    }
  }

  ~Office() override {
    node_.shutdown(nullptr);
    node_.join();
  }

  void on_leader_start(int64_t term) override { trial_.Leader(voter_, term); }

  void on_apply(braft::Iterator& records) override {
    for (; records.valid(); records.next()) {
      trial_.Apply(voter_, records.index(), records.data().to_string());
      if (auto* done = records.done()) {
        done->Run();
      }
    }
  }

  void Submit(uint64_t term, std::size_t request) {
    butil::IOBuf bytes;
    if (bytes.append(trial_.Command(request)) != 0) {
      throw std::runtime_error("cannot encode request");
    }

    braft::Task task;
    task.expected_term = static_cast<int64_t>(term);
    task.data = &bytes;
    task.done = new Completion(trial_);
    node_.apply(task);
  }

 private:
  Trial& trial_;
  std::size_t voter_;
  braft::Node node_;
};

}  // namespace

void Serve(Trial& trial, bool batch) {
  if (batch) {
    throw std::invalid_argument("only raft_live accepts --batch");
  }

#ifndef QUORUMKIT_NODE_SHIM
  // Match the driver's file sync on this platform. No byte threshold.
#ifdef __APPLE__
  constexpr auto fsync = "false";  // Select F_FULLFSYNC.
#else
  constexpr auto fsync = "true";
#endif
  if (GFLAGS_NAMESPACE::SetCommandLineOption("raft_sync", "true").empty() ||
      GFLAGS_NAMESPACE::SetCommandLineOption("raft_sync_policy", "0").empty() ||
      GFLAGS_NAMESPACE::SetCommandLineOption("raft_use_fsync_rather_than_fdatasync", fsync).empty()) {
    throw std::runtime_error("cannot select synchronous stock writes");
  }
#endif

  std::vector<Listener> listeners(trial.Voters());
  std::vector<braft::PeerId> voters;
  for (const auto& listener : listeners) {
    voters.push_back(listener.peer);
  }

  std::vector<std::unique_ptr<Office>> offices(trial.Voters());
  for (auto i = trial.Voters(); i-- > 0;) {
    offices[i] = std::make_unique<Office>(trial, i, voters);
  }

  trial.Run([&](uint64_t term, std::size_t first, std::size_t count) {
    for (std::size_t i = first; i < first + count; ++i) {
      offices.front()->Submit(term, i);
    }
  });
}

}  // namespace registry
