#include "quorumkit/raft/simulation.h"

#include <utility>

#include "../../instance.hpp"
#include "../../simulation/network.hpp"
#include "schedule.hpp"

// Alice has a position in the log. Can the Registry confirm her correction?
// Wait for the driver to apply that term and index, then let the host
// match the command to its own result. A deadline can pass between the
// local append and the first reply. Never resubmit that command here.
namespace raft = quorumkit::raft;
using raft::simulation::Check;
using raft::simulation::Schedule;
using raft::simulation::Voter;

namespace {

bool ValidTimeout(uint64_t ms) { return ms > 0 && ms <= 60000; }

}  // namespace

struct quorumkit_raft_simulation {
  const uint64_t group = quorumkit::NewInstance();
  Schedule schedule;
  std::string command;
  bool stopped = false;

  quorumkit_raft_simulation(size_t count, uint64_t seed) : schedule(count, seed) {}

  quorumkit_raft_sim_peer Peer(size_t id) const { return {group, id, schedule.voters[id].generation}; }

  Voter* Find(quorumkit_raft_sim_peer peer) {
    if (peer.group != group || peer.id >= schedule.voters.size()) {
      return nullptr;
    }

    auto& voter = schedule.voters[peer.id];
    return voter.generation == peer.generation ? &voter : nullptr;
  }
};

namespace {

// No exception may cross the C boundary. A failed driver or allocation
// may have left a partial event. The caller can only close that group.
template <typename Action>
quorumkit_raft_sim_status Run(quorumkit_raft_simulation* sim, Action action) {
  if (!sim) {
    return QUORUMKIT_RAFT_SIM_INVALID;
  }
  if (sim->stopped) {
    return QUORUMKIT_RAFT_SIM_STOPPED;
  }
  if (!sim->schedule.applied.empty()) {
    return QUORUMKIT_RAFT_SIM_NEEDS_APPLY;
  }

  try {
    return action(sim->schedule);
  } catch (...) {
    sim->stopped = true;
    return QUORUMKIT_RAFT_SIM_STOPPED;
  }
}

}  // namespace

quorumkit_raft_sim_status quorumkit_raft_sim_open(uint64_t voters, uint64_t seed, quorumkit_raft_simulation** out) {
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

quorumkit_raft_sim_status quorumkit_raft_sim_next(quorumkit_raft_simulation* sim, quorumkit_raft_sim_command* out) {
  if (!sim || !out) {
    return QUORUMKIT_RAFT_SIM_INVALID;
  }
  if (sim->stopped) {
    return QUORUMKIT_RAFT_SIM_STOPPED;
  }

  auto& queue = sim->schedule.applied;
  if (queue.empty()) {
    return QUORUMKIT_RAFT_SIM_EMPTY;
  }

  auto& entry = queue.front();
  sim->command = std::move(entry.command);
  *out = {sim->Peer(entry.peer),
          {sim->group, entry.position.term, entry.position.index},
          reinterpret_cast<const uint8_t*>(sim->command.data()),
          sim->command.size()};
  queue.pop_front();
  return QUORUMKIT_RAFT_SIM_OK;
}

quorumkit_raft_sim_status quorumkit_raft_sim_in_flight(quorumkit_raft_simulation* sim, uint64_t* packets) {
  return Run(sim, [&](const Schedule& schedule) {
    if (!packets) return QUORUMKIT_RAFT_SIM_INVALID;

    *packets = schedule.InFlight();
    return QUORUMKIT_RAFT_SIM_OK;
  });
}

quorumkit_raft_sim_status quorumkit_raft_sim_voter(quorumkit_raft_simulation* sim, uint64_t id,
                                                   quorumkit_raft_sim_peer* out) {
  return Run(sim, [&](Schedule& schedule) {
    if (!out || id >= schedule.voters.size() || !schedule.voters[id].driver) {
      return QUORUMKIT_RAFT_SIM_INVALID;
    }

    *out = sim->Peer(id);
    return QUORUMKIT_RAFT_SIM_OK;
  });
}

quorumkit_raft_sim_status quorumkit_raft_sim_wait_for_leader(quorumkit_raft_simulation* sim, uint64_t timeout_ms,
                                                             quorumkit_raft_sim_peer* out) {
  return Run(sim, [&](Schedule& schedule) {
    if (!out || !ValidTimeout(timeout_ms)) {
      return QUORUMKIT_RAFT_SIM_INVALID;
    }

    const bool ready = schedule.Wait(timeout_ms, [&] {
      for (size_t id = 0; id < schedule.voters.size(); ++id) {
        const auto& voter = schedule.voters[id];
        if (voter.driver && voter.View().leader_ready) {
          *out = sim->Peer(id);
          return true;
        }
      }

      return false;
    });

    return ready ? QUORUMKIT_RAFT_SIM_OK : QUORUMKIT_RAFT_SIM_TIMED_OUT;
  });
}

quorumkit_raft_sim_status quorumkit_raft_sim_submit(quorumkit_raft_simulation* sim, quorumkit_raft_sim_peer leader,
                                                    const uint8_t* data, size_t size, uint64_t timeout_ms,
                                                    quorumkit_raft_sim_position* out) {
  return Run(sim, [&](Schedule& schedule) {
    auto* voter = sim->Find(leader);
    if (!voter || !voter->driver || !out || !ValidTimeout(timeout_ms) || size > 65536 || (size && !data)) {
      return QUORUMKIT_RAFT_SIM_INVALID;
    }

    const auto view = voter->View();
    if (!view.leader_ready) {
      return QUORUMKIT_RAFT_SIM_NOT_LEADER;
    }

    const std::string_view command(size ? reinterpret_cast<const char*>(data) : "", size);
    raft::LogPosition position;
    Check(voter->driver->Submit(schedule.Now(), view.term, command, position));
    schedule.Send(leader.id);

    const bool finished = schedule.Wait(timeout_ms, [&] {
      return voter->driver->AppliedIndex() >= position.index || voter->View().term != position.term;
    });
    if (!finished || !voter->Applied(position) || voter->disk.log.at(position.index - 1).data != command) {
      return QUORUMKIT_RAFT_SIM_UNKNOWN;
    }

    *out = {sim->group, position.term, position.index};
    return QUORUMKIT_RAFT_SIM_OK;
  });
}

quorumkit_raft_sim_status quorumkit_raft_sim_read_with_quorum(quorumkit_raft_simulation* sim,
                                                              quorumkit_raft_sim_peer leader, uint64_t timeout_ms) {
  return Run(sim, [&](Schedule& schedule) {
    auto* voter = sim->Find(leader);
    if (!voter || !voter->driver || !ValidTimeout(timeout_ms)) {
      return QUORUMKIT_RAFT_SIM_INVALID;
    }

    const auto view = voter->View();
    if (!view.leader_ready) {
      return QUORUMKIT_RAFT_SIM_NOT_LEADER;
    }

    raft::ReadQuorum read;
    Check(voter->driver->BeginReadQuorum(schedule.Now(), view.term, read));
    schedule.Send(leader.id);

    std::error_code error;
    const bool finished = schedule.Wait(timeout_ms, [&] {
      error = voter->driver->CheckReadQuorum(read);
      return error != std::errc::resource_unavailable_try_again;
    });
    if (!finished) {
      return QUORUMKIT_RAFT_SIM_TIMED_OUT;
    }
    if (error == std::errc::operation_not_permitted) {
      return QUORUMKIT_RAFT_SIM_NOT_LEADER;
    }

    Check(error);
    return QUORUMKIT_RAFT_SIM_OK;
  });
}

quorumkit_raft_sim_status quorumkit_raft_sim_read_at_least(quorumkit_raft_simulation* sim, quorumkit_raft_sim_peer peer,
                                                           quorumkit_raft_sim_position position, uint64_t timeout_ms) {
  return Run(sim, [&](Schedule& schedule) {
    auto* voter = sim->Find(peer);
    if (!voter || !voter->driver || !ValidTimeout(timeout_ms) || position.group != sim->group || position.index == 0 ||
        position.term == 0) {
      return QUORUMKIT_RAFT_SIM_INVALID;
    }

    if (!schedule.Wait(timeout_ms, [&] { return voter->driver->AppliedIndex() >= position.index; })) {
      return QUORUMKIT_RAFT_SIM_TIMED_OUT;
    }

    return voter->Applied({position.term, position.index}) ? QUORUMKIT_RAFT_SIM_OK : QUORUMKIT_RAFT_SIM_INVALID;
  });
}

quorumkit_raft_sim_status quorumkit_raft_sim_crash(quorumkit_raft_simulation* sim, quorumkit_raft_sim_peer peer) {
  return Run(sim, [&](Schedule&) {
    auto* voter = sim->Find(peer);
    if (!voter || !voter->driver) {
      return QUORUMKIT_RAFT_SIM_INVALID;
    }

    voter->driver.reset();
    return QUORUMKIT_RAFT_SIM_OK;
  });
}

quorumkit_raft_sim_status quorumkit_raft_sim_restart(quorumkit_raft_simulation* sim, quorumkit_raft_sim_peer crashed,
                                                     quorumkit_raft_sim_peer* out) {
  return Run(sim, [&](Schedule& schedule) {
    auto* voter = sim->Find(crashed);
    if (!voter || voter->driver || !out) {
      return QUORUMKIT_RAFT_SIM_INVALID;
    }

    schedule.Start(crashed.id);
    *out = sim->Peer(crashed.id);
    return QUORUMKIT_RAFT_SIM_OK;
  });
}
