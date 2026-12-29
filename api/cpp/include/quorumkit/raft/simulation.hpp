#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "quorumkit/raft/simulation.h"

namespace quorumkit::raft {

// Can the next leader tell Bob which name Alice changed? Give each voter
// a copy of the initial state. Replay the same command bytes after a crash.
// Each voter has its own disk. The group shares a clock and packet queue.
// Open, use and destroy a group on one thread. Waits last 1 to 60,000
// virtual milliseconds. Each wait advances the whole group.
template <class State, class Result>
class Simulation final {
 public:
  using Voter = quorumkit_raft_sim_peer;         // Group, zero-based ID and incarnation.
  using Position = quorumkit_raft_sim_position;  // Group, term and one-based log index.
  using Apply = std::function<Result(State&, std::string_view)>;
  using Wait = std::chrono::milliseconds;

  struct Reply {
    Position position;
    Result result;
  };

  class NotLeader final : public std::runtime_error {
   public:
    NotLeader() : std::runtime_error("Wait for a ready Raft leader") {}
  };

  class TimedOut final : public std::runtime_error {
   public:
    TimedOut() : std::runtime_error("The Raft wait ran out of virtual time") {}
  };

  class OutcomeUnknown final : public std::runtime_error {
   public:
    OutcomeUnknown() : std::runtime_error("The command may still commit") {}
  };

  // Use 1 to 64 voters. The same seed and calls repeat the schedule.
  // Apply borrows the command for one call. Keep the state and result
  // self-contained. Throwing from Apply stops the whole simulation.
  Simulation(State initial, Apply apply, uint64_t voters = 3, uint64_t seed = 42)
      : initial_(std::move(initial)), apply_(std::move(apply)) {
    if (!apply_) {
      throw std::invalid_argument("Give each voter an application rule");
    }

    quorumkit_raft_simulation* group;
    Check(quorumkit_raft_sim_open(voters, seed, &group));
    group_.reset(group);
    states_.assign(voters, Local{initial_});
  }

  Simulation(const Simulation&) = delete;
  Simulation& operator=(const Simulation&) = delete;

  [[nodiscard]] Voter WaitForLeader(Wait timeout = Wait{10000}) {
    Voter leader;
    Finish(quorumkit_raft_sim_wait_for_leader(Handle(), timeout.count(), &leader));
    return leader;
  }

  [[nodiscard]] Voter GetVoter(uint64_t id) {
    Voter voter;
    Finish(quorumkit_raft_sim_voter(Handle(), id, &voter));
    return voter;
  }

  // Submit up to 65,536 bytes. A follower refuses the call. An admitted
  // command can take effect after the deadline. Check before retrying.
  [[nodiscard]] Reply Submit(Voter leader, std::string_view command, Wait timeout = Wait{10000}) {
    Position position{};
    const auto* data = reinterpret_cast<const uint8_t*>(command.data());
    const auto status = quorumkit_raft_sim_submit(Handle(), leader, data, command.size(), timeout.count(), &position);

    auto result = Finish(status, {.leader = leader.id, .position = &position});
    if (!result) {
      group_.reset();
      throw std::logic_error("Missing application result at the committed position");
    }

    return {position, std::move(*result)};
  }

  // Confirm leadership with a fresh majority and wait for local application.
  [[nodiscard]] State ReadWithQuorum(Voter leader, Wait timeout = Wait{10000}) {
    Finish(quorumkit_raft_sim_read_with_quorum(Handle(), leader, timeout.count()));
    return states_.at(leader.id).state;
  }

  // This voter can have applied later commands. A position from another
  // group or a voter handle from before a restart fails the check.
  [[nodiscard]] State ReadAtLeast(Voter voter, Position position, Wait timeout = Wait{10000}) {
    Finish(quorumkit_raft_sim_read_at_least(Handle(), voter, position, timeout.count()));
    return states_.at(voter.id).state;
  }

  // Count queued requests and replies, including packets sent by a crashed voter.
  [[nodiscard]] uint64_t PacketsInFlight() const {
    uint64_t packets;
    Check(quorumkit_raft_sim_in_flight(Handle(), &packets));
    return packets;
  }

  void Crash(Voter voter) { Finish(quorumkit_raft_sim_crash(Handle(), voter)); }

  [[nodiscard]] Voter Restart(Voter crashed) {
    Voter restarted;
    const auto status = quorumkit_raft_sim_restart(Handle(), crashed, &restarted);
    Finish(status, {.restart = crashed.id});
    return restarted;
  }

 private:
  // Even a bool state needs a reference that Apply can update in place.
  struct Local {
    State state;
  };

  static void Check(quorumkit_raft_sim_status status) {
    switch (status) {
      case QUORUMKIT_RAFT_SIM_OK:
        return;
      case QUORUMKIT_RAFT_SIM_INVALID:
        throw std::invalid_argument("Check the Raft group, voter, position, command and wait");
      case QUORUMKIT_RAFT_SIM_NOT_LEADER:
        throw NotLeader();
      case QUORUMKIT_RAFT_SIM_TIMED_OUT:
        throw TimedOut();
      case QUORUMKIT_RAFT_SIM_UNKNOWN:
        throw OutcomeUnknown();
      default:
        throw std::runtime_error("Raft simulation stopped");
    }
  }

  quorumkit_raft_simulation* Handle() const {
    if (std::this_thread::get_id() != owner_ || !group_) {
      throw std::logic_error("Use an open Raft simulation on its owner thread outside Apply");
    }

    return group_.get();
  }

  struct Application {
    uint64_t leader = 0;
    const Position* position = nullptr;
    std::optional<uint64_t> restart = std::nullopt;
  };

  std::optional<Result> Finish(quorumkit_raft_sim_status status, Application call = {}) {
    // Take the handle out while applying. A reentrant call cannot advance
    // the queue. An exception closes the group before another read.
    auto group = std::move(group_);

    // Reset before replay. A refused restart leaves the running voter alone.
    if (call.restart && status == QUORUMKIT_RAFT_SIM_OK) {
      states_.at(*call.restart).state = initial_;
    }

    std::optional<Result> answer;
    for (;;) {
      quorumkit_raft_sim_command entry;
      const auto next = quorumkit_raft_sim_next(group.get(), &entry);
      if (next == QUORUMKIT_RAFT_SIM_EMPTY) {
        break;
      }

      Check(next);

      // One call can apply several entries on several voters. Only this
      // leader's result at the requested position answers the proposal.
      const auto* bytes = reinterpret_cast<const char*>(entry.data);
      auto result = apply_(states_.at(entry.peer.id).state, {bytes, entry.size});
      const auto* wanted = call.position;
      if (wanted && entry.peer.id == call.leader && entry.position.group == wanted->group &&
          entry.position.term == wanted->term && entry.position.index == wanted->index) {
        answer.emplace(std::move(result));
      }
    }

    // Even a timeout can deliver earlier commands. Drain those first.
    group_ = std::move(group);
    Check(status);
    return answer;
  }

  using Group = std::unique_ptr<quorumkit_raft_simulation, decltype(&quorumkit_raft_sim_close)>;

  const std::thread::id owner_ = std::this_thread::get_id();
  State initial_;
  Apply apply_;
  std::vector<Local> states_;
  Group group_{nullptr, quorumkit_raft_sim_close};
};

}  // namespace quorumkit::raft
