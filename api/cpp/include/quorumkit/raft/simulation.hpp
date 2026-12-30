#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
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

  // Use the same codec at every voter. Decode into private state before
  // the driver can publish an image or discard a prefix.
  struct Snapshots {
    std::function<std::string(const State&)> encode;
    std::function<State(std::string_view)> decode;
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
  Simulation(State initial, Apply apply, uint64_t voters = 3, uint64_t seed = 42, Snapshots snapshots = {})
      : initial_(std::move(initial)), apply_(std::move(apply)), snapshots_(std::move(snapshots)) {
    if (static_cast<bool>(snapshots_.encode) != static_cast<bool>(snapshots_.decode)) {
      throw std::invalid_argument("Give the simulation both snapshot callbacks");
    }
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
    quorumkit_raft_sim_result reply{};
    Finish(quorumkit_raft_sim_wait_for_leader(Handle(), timeout.count(), &reply.peer), reply);
    return reply.peer;
  }

  [[nodiscard]] Voter GetVoter(uint64_t id) {
    Voter voter;
    Check(quorumkit_raft_sim_voter(Handle(), id, &voter));
    return voter;
  }

  // Submit up to 65,536 bytes. A follower refuses the call. An admitted
  // command can take effect after the deadline. Check before retrying.
  [[nodiscard]] Reply Submit(Voter leader, std::string_view command, Wait timeout = Wait{10000}) {
    quorumkit_raft_sim_result reply{};
    const auto* data = reinterpret_cast<const uint8_t*>(command.data());
    const auto status =
        quorumkit_raft_sim_submit(Handle(), leader, data, command.size(), timeout.count(), &reply.position);

    auto result = Finish(status, reply);
    if (!result) {
      group_.reset();
      throw std::logic_error("Missing application result at the committed position");
    }

    return {reply.position, std::move(*result)};
  }

  // Confirm leadership with a fresh majority and wait for local application.
  [[nodiscard]] State ReadWithQuorum(Voter leader, Wait timeout = Wait{10000}) {
    quorumkit_raft_sim_result reply{};
    Finish(quorumkit_raft_sim_read_with_quorum(Handle(), leader, timeout.count()), reply);
    return states_.at(leader.id).state;
  }

  // This voter can have applied later commands. A position from another
  // group or a voter handle from before a restart fails the check.
  [[nodiscard]] State ReadAtLeast(Voter voter, Position position, Wait timeout = Wait{10000}) {
    quorumkit_raft_sim_result reply{};
    Finish(quorumkit_raft_sim_read_at_least(Handle(), voter, position, timeout.count()), reply);
    return states_.at(voter.id).state;
  }

  // Count queued requests and replies, including packets sent by a crashed voter.
  [[nodiscard]] uint64_t PacketsInFlight() const {
    uint64_t packets;
    Check(quorumkit_raft_sim_in_flight(Handle(), &packets));
    return packets;
  }

  // Save through the last applied entry. Include saved request results
  // in the state if a caller may retry after losing a reply.
  void SaveSnapshot(Voter voter) {
    const auto current = GetVoter(voter.id);
    if (!snapshots_.encode || current.group != voter.group || current.generation != voter.generation) {
      throw std::invalid_argument("Check the voter and snapshot codec");
    }

    auto group = std::move(group_);
    const auto bytes = snapshots_.encode(states_.at(voter.id).state);
    group_ = std::move(group);
    Check(quorumkit_raft_sim_save(Handle(), voter, reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size()));
  }

  void Crash(Voter voter) {
    Check(quorumkit_raft_sim_crash(Handle(), voter));
    auto group = std::move(group_);
    states_.at(voter.id).state = initial_;
    group_ = std::move(group);
  }

  [[nodiscard]] Voter Restart(Voter crashed) {
    quorumkit_raft_sim_result reply{};
    Finish(quorumkit_raft_sim_restart(Handle(), crashed, &reply.peer), reply);
    return reply.peer;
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

  std::optional<Result> Finish(quorumkit_raft_sim_status status, quorumkit_raft_sim_result& reply) {
    // Keep the group out of reach throughout the callbacks. An exception
    // closes it before any later request can observe partial application.
    auto group = std::move(group_);
    std::optional<State> candidate;
    std::optional<Result> answer;
    while (status == QUORUMKIT_RAFT_SIM_NEEDS_APPLY) {
      quorumkit_raft_sim_event event;
      Check(quorumkit_raft_sim_pending(group.get(), &event));
      auto& state = states_.at(event.peer.id).state;
      const std::string_view bytes(reinterpret_cast<const char*>(event.data), event.size);
      switch (event.kind) {
        case QUORUMKIT_RAFT_SIM_VALIDATE:
          candidate.emplace(snapshots_.decode(bytes));
          break;
        case QUORUMKIT_RAFT_SIM_ACTIVATE:
          state = std::move(candidate.value());
          candidate.reset();
          break;
        case QUORUMKIT_RAFT_SIM_APPLY: {
          auto result = apply_(state, bytes);
          if (event.submitted) answer.emplace(std::move(result));
          break;
        }
      }

      // Finish ends the borrow of bytes and resumes the original wait.
      status = quorumkit_raft_sim_finish(group.get(), event.ticket, &reply);
    }

    group_ = std::move(group);
    Check(status);
    return answer;
  }

  using Group = std::unique_ptr<quorumkit_raft_simulation, decltype(&quorumkit_raft_sim_close)>;

  const std::thread::id owner_ = std::this_thread::get_id();
  State initial_;
  Apply apply_;
  Snapshots snapshots_;
  std::vector<Local> states_;
  Group group_{nullptr, quorumkit_raft_sim_close};
};

}  // namespace quorumkit::raft
