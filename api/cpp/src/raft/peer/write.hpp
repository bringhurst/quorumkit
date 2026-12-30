#pragma once

#include <atomic>
#include <cstdint>
#include <string>
#include <string_view>

#include "quorumkit/raft/peer.h"

// Alice can hang up while the owner is saving her command. Race only
// the decision to wait. The owner alone touches the command and position.
struct quorumkit_raft_write {
  using Result = quorumkit_raft_peer_result;
  enum class Stage { kQueued, kAdmitted, kCancelled, kUnknown, kApplied };

  const uint64_t instance;
  const uint64_t term;
  const uint64_t deadline;
  std::string command;
  quorumkit_raft_log_position proposal{};

  quorumkit_raft_write(uint64_t peer, uint64_t expected_term, uint64_t until, std::string_view bytes)
      : instance(peer), term(expected_term), deadline(until), command(bytes) {}

  // Only this transition hands a command to Raft. If cancellation won
  // first, the owner cannot write even one byte of the proposal.
  Result Start(uint64_t now) {
    auto stage = Stage::kQueued;
    const bool expired = now >= deadline;
    if (stage_.compare_exchange_strong(stage, expired ? Stage::kCancelled : Stage::kAdmitted)) {
      return expired ? QUORUMKIT_RAFT_PEER_CANCELLED : QUORUMKIT_RAFT_PEER_OK;
    }

    return stage == Stage::kCancelled ? QUORUMKIT_RAFT_PEER_CANCELLED : QUORUMKIT_RAFT_PEER_INVALID;
  }

  void Refused() {
    // A caller that already left with an unknown outcome keeps it.
    auto stage = Stage::kAdmitted;
    stage_.compare_exchange_strong(stage, Stage::kCancelled);
  }

  Result Cancel() {
    auto stage = Stage::kQueued;
    if (stage_.compare_exchange_strong(stage, Stage::kCancelled)) {
      return QUORUMKIT_RAFT_PEER_CANCELLED;
    }

    return Finish(Stage::kUnknown);
  }

  Result Check(uint64_t now, uint64_t current_term, uint64_t applied) {
    // Within one leader term the proposal cannot be replaced (Raft §5.3).
    // After a term change the same index may contain another command.
    // An earlier success stays final in either case.
    if (now >= deadline || current_term != term) {
      return Cancel();
    }
    if (proposal.index && applied >= proposal.index) {
      return Finish(Stage::kApplied);
    }

    return Status(stage_.load());
  }

 private:
  static Result Status(Stage stage) {
    switch (stage) {
      case Stage::kApplied:
        return QUORUMKIT_RAFT_PEER_OK;
      case Stage::kCancelled:
        return QUORUMKIT_RAFT_PEER_CANCELLED;
      case Stage::kUnknown:
        return QUORUMKIT_RAFT_PEER_UNKNOWN;
      default:
        return QUORUMKIT_RAFT_PEER_PENDING;
    }
  }

  Result Finish(Stage answer) {
    auto stage = Stage::kAdmitted;
    return Status(stage_.compare_exchange_strong(stage, answer) ? answer : stage);
  }

  std::atomic<Stage> stage_{Stage::kQueued};
};
