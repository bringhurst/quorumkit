#include <memory>
#include <system_error>
#include <utility>
#include <vector>

#include "quorumkit/braft/live_replica.hpp"
#include "trial.hpp"

namespace registry {

namespace host = quorumkit::braft;

// The trial owns the bytes through shutdown. Each proposal gets its
// local save callback before a single voter can apply the first entry.
static void Submit(Trial& trial, host::Driver& driver, host::TimeMs now, uint64_t term, std::size_t first,
                   std::size_t count) {
  std::size_t next = first;
  const auto saved = [&](auto position) {
    if (next == first + count || position.index != next + 2 || position.term != term) {
      trial.Reject();
      return;
    }

    trial.Saved(next++);
  };

  quorumkit::raft::LogPosition last;
  std::error_code ec;
  if (count == 1) {
    trial.Start(first);
    ec = driver.Submit(now, term, trial.Command(first), last, saved);
  } else {
    std::vector<host::Driver::Proposal> queue;
    queue.reserve(count);
    for (std::size_t i = first; i < first + count; ++i) {
      trial.Start(i);
      queue.push_back({term, trial.Command(i)});
    }

    ec = driver.SubmitBatch(now, queue, last, saved);
  }

  if (ec || next != first + count || last.index != next + 1 || last.term != term) {
    trial.Reject();
  }
}

void Serve(Trial& trial, bool batch) {
  std::vector<std::shared_ptr<host::LiveRuntime>> listeners;
  std::vector<std::string> voters;
  std::error_code ec;
  for (std::size_t i = 0; i < trial.Voters(); ++i) {
    const auto local = [](auto, const auto& caller) { return caller.remote_ip == "127.0.0.1"; };
    auto runtime = host::LiveRuntime::Start({.listen = "127.0.0.1:0", .authorize = local}, ec);
    if (!runtime) {
      throw std::system_error(ec, "start the brpc listener");
    }

    voters.push_back(runtime->Address() + ":7");
    listeners.push_back(std::move(runtime));
  }

  // Start the front desk last. The other offices give it time to win
  // the election before they try to lead the group themselves.
  std::vector<std::unique_ptr<host::LiveReplica>> offices(trial.Voters());
  for (auto i = trial.Voters(); i-- > 0;) {
    host::LiveReplica::Options options;
    options.replica = {.data_directory = trial.Directory(i),
                       .group_id = "registry",
                       .local_peer = voters[i],
                       .snapshot_voters = {voters, {}}};
    options.driver.election_timeout_ms = i ? 5000 : 500;
    options.driver.election_jitter_ms = 0;
    options.driver.heartbeat_ms = options.driver.election_timeout_ms / 10;
    options.driver.record_initial_voters = true;

    host::LiveReplica::Callbacks callbacks;
    callbacks.view = [&, i](const host::ReplicaView& view) {
      if (view.leader_ready) {
        trial.Leader(i, view.status.hard_state.term);
      }
    };
    callbacks.apply = [&, i](uint64_t index, const host::StoredLogRecord& entry) {
      if (entry.type == host::EntryType::kData) {
        trial.Apply(i, index, entry.payload);
      }

      return std::error_code{};
    };
    callbacks.failed = [&](std::error_code) { trial.Reject(); };
    offices[i] = host::LiveReplica::Open(listeners[i], std::move(options), std::move(callbacks), ec);
    if (!offices[i]) {
      throw std::system_error(ec, "open the voter");
    }
  }

  // Use only the calls already waiting. A lone write goes straight to
  // the worker in both runs.
  trial.Run([&](uint64_t term, std::size_t first, std::size_t count) {
    const auto step = batch ? count : 1;
    for (std::size_t i = first; i < first + count; i += step) {
      const auto send = [&trial, term, i, step](host::Driver& driver, host::TimeMs now) {
        Submit(trial, driver, now, term, i, step);
      };

      if (!offices.front()->Post(send)) {
        trial.Reject();
      }
    }
  });
}

}  // namespace registry
