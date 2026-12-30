// Record the commands that reach each desk. Stop at a snapshot so the
// test can interrupt the owner on either side of publication.
#pragma once

#include <cassert>

#include "schedule.hpp"

namespace quorumkit::raft::simulation {

class Desk : public Schedule {
 public:
  using Schedule::Schedule;

  template <typename Predicate>
  Progress Until(TimeMs deadline, Predicate ready) {
    for (;;) {
      auto result = Schedule::Until(deadline, ready);
      if (result != Progress::kNeedsHost || Pending()->ticket.phase != Update::Phase::kApply) {
        return result;
      }

      applied.push_back(*Pending());
      const auto ticket = Pending()->ticket;
      assert(Finish(ticket) && !Finish(ticket));
    }
  }

  template <typename Predicate>
  bool Wait(TimeMs timeout, Predicate ready) {
    return Until(Deadline(timeout), ready) == Progress::kReady;
  }

  std::vector<Update> applied;
};

}  // namespace quorumkit::raft::simulation
