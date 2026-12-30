#include "quorumkit/raft/simulation.h"

#include <functional>
#include <utility>

#include "schedule.hpp"

// Alice has a position in the log. Can the Registry confirm her correction?
// Stop at each application callback. Use the same wait and deadline when
// the owner returns. Only the result at Alice's voter, position and bytes
// can complete her submission.
namespace raft = quorumkit::raft;
using raft::simulation::Check;
using raft::simulation::Schedule;
using raft::simulation::Update;
using raft::simulation::Voter;

namespace {

using Status = quorumkit_raft_sim_status;
using Result = quorumkit_raft_sim_result;
using Peer = quorumkit_raft_sim_peer;
using Position = quorumkit_raft_sim_position;

bool ValidTimeout(uint64_t ms) { return ms > 0 && ms <= 60000; }

struct Submission {
  Peer leader;
  raft::LogPosition position;
  std::string command;
  bool applied = false;

  bool Matches(const Update& update) const {
    const auto& ticket = update.ticket;
    return ticket.phase == Update::Phase::kApply && ticket.group == leader.group && ticket.peer == leader.id &&
           ticket.generation == leader.generation && update.position.term == position.term &&
           update.position.index == position.index && update.command == command;
  }
};

}  // namespace

struct quorumkit_raft_simulation {
  Schedule schedule;
  const uint64_t group = schedule.Group();
  bool stopped = false;
  uint64_t offered = 0;
  std::optional<Submission> submission;
  raft::TimeMs deadline = 0;
  // EMPTY means the caller is still waiting. Capture owned arguments
  // across the pause. No pointer into the caller's stack may escape.
  std::function<Status(Result&)> poll;

  quorumkit_raft_simulation(size_t count, uint64_t seed) : schedule(count, seed) {}

  Peer Handle(size_t id) const { return {group, id, schedule.voters[id].generation}; }

  Voter* Find(Peer peer) {
    if (peer.group != group || peer.id >= schedule.voters.size()) {
      return nullptr;
    }

    auto& voter = schedule.voters[peer.id];
    return voter.generation == peer.generation ? &voter : nullptr;
  }

  Status Resume(Result& result) {
    Status status = QUORUMKIT_RAFT_SIM_EMPTY;
    const auto progress = schedule.Until(deadline, [&] {
      status = poll(result);
      return status != QUORUMKIT_RAFT_SIM_EMPTY;
    });
    if (progress == Schedule::Progress::kNeedsHost) {
      return QUORUMKIT_RAFT_SIM_NEEDS_APPLY;
    }

    if (progress == Schedule::Progress::kTimedOut) {
      status = submission ? QUORUMKIT_RAFT_SIM_UNKNOWN : QUORUMKIT_RAFT_SIM_TIMED_OUT;
    }
    poll = {};
    submission.reset();
    return status;
  }

  Status Wait(uint64_t ms, std::function<Status(Result&)> ready, Peer* peer = nullptr, Position* position = nullptr) {
    deadline = schedule.Deadline(ms);
    poll = std::move(ready);
    Result result{};
    const auto status = Resume(result);
    if (status == QUORUMKIT_RAFT_SIM_OK) {
      if (peer) *peer = result.peer;
      if (position) *position = result.position;
    }
    return status;
  }
};

namespace {

// No exception may cross the C boundary. A failed driver or allocation
// may have left a partial event. The caller can only close that group.
template <typename Action>
Status Run(quorumkit_raft_simulation* sim, Action action, bool drain = false) {
  if (!sim) return QUORUMKIT_RAFT_SIM_INVALID;
  if (sim->stopped) return QUORUMKIT_RAFT_SIM_STOPPED;
  if (!drain && sim->schedule.Pending()) return QUORUMKIT_RAFT_SIM_NEEDS_APPLY;

  try {
    return action(sim->schedule);
  } catch (...) {
    sim->stopped = true;
    return QUORUMKIT_RAFT_SIM_STOPPED;
  }
}

}  // namespace

Status quorumkit_raft_sim_open(uint64_t voters, uint64_t seed, quorumkit_raft_simulation** out) {
  if (!out || voters == 0 || voters > 64) {
    return QUORUMKIT_RAFT_SIM_INVALID;
  }

  try {
    *out = new quorumkit_raft_simulation(voters, seed);
    return QUORUMKIT_RAFT_SIM_OK;
  } catch (...) {
    return QUORUMKIT_RAFT_SIM_STOPPED;
  }
}

void quorumkit_raft_sim_close(quorumkit_raft_simulation* sim) { delete sim; }

Status quorumkit_raft_sim_pending(quorumkit_raft_simulation* sim, quorumkit_raft_sim_event* out) {
  return Run(
      sim,
      [&](const Schedule& schedule) {
        if (!out) return QUORUMKIT_RAFT_SIM_INVALID;
        const auto* update = schedule.Pending();
        if (!update) return QUORUMKIT_RAFT_SIM_EMPTY;

        const auto& ticket = update->ticket;
        const auto position = update->position;
        auto kind = QUORUMKIT_RAFT_SIM_APPLY;
        std::string_view bytes = update->command;
        if (ticket.phase == Update::Phase::kValidate) {
          kind = QUORUMKIT_RAFT_SIM_VALIDATE;
          bytes = update->image->state;
        } else if (ticket.phase == Update::Phase::kActivate) {
          kind = QUORUMKIT_RAFT_SIM_ACTIVATE;
        }

        sim->offered = ticket.operation;
        *out = {sim->Handle(ticket.peer),
                {sim->group, position.term, position.index},
                sim->offered,
                kind,
                sim->submission && sim->submission->Matches(*update),
                reinterpret_cast<const uint8_t*>(bytes.data()),
                bytes.size()};
        return QUORUMKIT_RAFT_SIM_OK;
      },
      true);
}

Status quorumkit_raft_sim_finish(quorumkit_raft_simulation* sim, uint64_t ticket, Result* out) {
  return Run(
      sim,
      [&](Schedule& schedule) {
        const auto* update = schedule.Pending();
        if (!out || !update || ticket != sim->offered || ticket != update->ticket.operation) {
          return QUORUMKIT_RAFT_SIM_INVALID;
        }

        // Finish can destroy the borrowed bytes or replace the ticket with
        // an activation. Record the match before releasing this callback.
        const bool matched = sim->submission && sim->submission->Matches(*update);
        sim->offered = 0;
        if (!schedule.Finish(update->ticket)) return QUORUMKIT_RAFT_SIM_INVALID;
        if (matched) sim->submission->applied = true;

        Result result{};
        const auto status = sim->Resume(result);
        if (status == QUORUMKIT_RAFT_SIM_OK) *out = result;
        return status;
      },
      true);
}

Status quorumkit_raft_sim_in_flight(quorumkit_raft_simulation* sim, uint64_t* packets) {
  return Run(sim, [&](const Schedule& schedule) {
    if (!packets) return QUORUMKIT_RAFT_SIM_INVALID;
    *packets = schedule.InFlight();
    return QUORUMKIT_RAFT_SIM_OK;
  });
}

Status quorumkit_raft_sim_voter(quorumkit_raft_simulation* sim, uint64_t id, Peer* out) {
  return Run(sim, [&](const Schedule& schedule) {
    if (!out || id >= schedule.voters.size() || !schedule.voters[id].driver) {
      return QUORUMKIT_RAFT_SIM_INVALID;
    }

    *out = sim->Handle(id);
    return QUORUMKIT_RAFT_SIM_OK;
  });
}

Status quorumkit_raft_sim_wait_for_leader(quorumkit_raft_simulation* sim, uint64_t timeout_ms, Peer* out) {
  return Run(sim, [&](Schedule&) {
    if (!out || !ValidTimeout(timeout_ms)) return QUORUMKIT_RAFT_SIM_INVALID;

    return sim->Wait(
        timeout_ms,
        [sim](Result& result) {
          const auto& voters = sim->schedule.voters;
          for (size_t id = 0; id < voters.size(); ++id) {
            if (voters[id].driver && voters[id].View().leader_ready) {
              result.peer = sim->Handle(id);
              return QUORUMKIT_RAFT_SIM_OK;
            }
          }
          return QUORUMKIT_RAFT_SIM_EMPTY;
        },
        out);
  });
}

Status quorumkit_raft_sim_submit(quorumkit_raft_simulation* sim, Peer leader, const uint8_t* data, size_t size,
                                 uint64_t timeout_ms, Position* out) {
  return Run(sim, [&](Schedule& schedule) {
    auto* voter = sim->Find(leader);
    if (!voter || !voter->driver || !out || !ValidTimeout(timeout_ms) || size > 65536 || (size && !data)) {
      return QUORUMKIT_RAFT_SIM_INVALID;
    }

    const auto view = voter->View();
    if (!view.leader_ready) return QUORUMKIT_RAFT_SIM_NOT_LEADER;

    auto& write = sim->submission.emplace();
    write.leader = leader;
    if (size) write.command.assign(reinterpret_cast<const char*>(data), size);
    Check(voter->driver->Submit(schedule.Now(), view.term, write.command, write.position));
    schedule.Send(leader.id);

    return sim->Wait(
        timeout_ms,
        [sim, voter](Result& result) {
          const auto& write = *sim->submission;
          const auto position = write.position;
          if (voter->driver->AppliedIndex() < position.index && voter->View().term == position.term) {
            return QUORUMKIT_RAFT_SIM_EMPTY;
          }
          if (!write.applied || !voter->Matches(position, write.command)) {
            return QUORUMKIT_RAFT_SIM_UNKNOWN;
          }

          result.position = {sim->group, position.term, position.index};
          return QUORUMKIT_RAFT_SIM_OK;
        },
        nullptr, out);
  });
}

Status quorumkit_raft_sim_read_with_quorum(quorumkit_raft_simulation* sim, Peer leader, uint64_t timeout_ms) {
  return Run(sim, [&](Schedule& schedule) {
    auto* voter = sim->Find(leader);
    if (!voter || !voter->driver || !ValidTimeout(timeout_ms)) return QUORUMKIT_RAFT_SIM_INVALID;

    const auto view = voter->View();
    if (!view.leader_ready) return QUORUMKIT_RAFT_SIM_NOT_LEADER;

    raft::ReadQuorum read;
    Check(voter->driver->BeginReadQuorum(schedule.Now(), view.term, read));
    schedule.Send(leader.id);
    return sim->Wait(timeout_ms, [voter, read](Result&) {
      const auto error = voter->driver->CheckReadQuorum(read);
      if (error == std::errc::resource_unavailable_try_again) return QUORUMKIT_RAFT_SIM_EMPTY;
      if (error == std::errc::operation_not_permitted) return QUORUMKIT_RAFT_SIM_NOT_LEADER;
      Check(error);
      return QUORUMKIT_RAFT_SIM_OK;
    });
  });
}

Status quorumkit_raft_sim_read_at_least(quorumkit_raft_simulation* sim, Peer peer, Position position,
                                        uint64_t timeout_ms) {
  return Run(sim, [&](Schedule&) {
    auto* voter = sim->Find(peer);
    if (!voter || !voter->driver || !ValidTimeout(timeout_ms) || position.group != sim->group || position.index == 0 ||
        position.term == 0) {
      return QUORUMKIT_RAFT_SIM_INVALID;
    }

    return sim->Wait(timeout_ms, [voter, position](Result&) {
      if (voter->driver->AppliedIndex() < position.index) return QUORUMKIT_RAFT_SIM_EMPTY;
      return voter->Applied({position.term, position.index}) ? QUORUMKIT_RAFT_SIM_OK : QUORUMKIT_RAFT_SIM_INVALID;
    });
  });
}

Status quorumkit_raft_sim_save(quorumkit_raft_simulation* sim, Peer peer, const uint8_t* data, size_t size) {
  return Run(sim, [&](Schedule& schedule) {
    const auto* voter = sim->Find(peer);
    if (!voter || !voter->driver || size > 64 * 1024 * 1024 || (size && !data)) return QUORUMKIT_RAFT_SIM_INVALID;

    const auto error = schedule.Save(peer.id, {size ? reinterpret_cast<const char*>(data) : "", size});
    if (error == std::errc::invalid_argument) return QUORUMKIT_RAFT_SIM_INVALID;
    Check(error);
    return QUORUMKIT_RAFT_SIM_OK;
  });
}

Status quorumkit_raft_sim_crash(quorumkit_raft_simulation* sim, Peer peer) {
  return Run(sim, [&](Schedule& schedule) {
    auto* voter = sim->Find(peer);
    if (!voter || !voter->driver) return QUORUMKIT_RAFT_SIM_INVALID;

    schedule.Crash(peer.id);
    return QUORUMKIT_RAFT_SIM_OK;
  });
}

Status quorumkit_raft_sim_restart(quorumkit_raft_simulation* sim, Peer crashed, Peer* out) {
  return Run(sim, [&](Schedule& schedule) {
    auto* voter = sim->Find(crashed);
    if (!voter || voter->driver || !out) return QUORUMKIT_RAFT_SIM_INVALID;

    schedule.Start(crashed.id);
    return sim->Wait(
        0,
        [sim, crashed](Result& result) {
          result.peer = sim->Handle(crashed.id);
          return QUORUMKIT_RAFT_SIM_OK;
        },
        out);
  });
}
