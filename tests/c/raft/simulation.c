#include "quorumkit/raft/simulation.h"

#include <assert.h>
#include <string.h>

// Alice submits three bytes and the leader dies. Will the replacement
// see all three before it applies Bob's change to Shirley? Check each
// voter's application stream, including replay at the front desk.
typedef quorumkit_raft_simulation Simulation;
typedef quorumkit_raft_sim_peer Peer;
typedef quorumkit_raft_sim_position Position;

enum { kWait = 10000 };
// A string copy would lose both the zero and the byte after it.
static const uint8_t kBinary[] = {'S', 0, 255};
static const uint8_t kShirley[] = "Shirley";

typedef struct {
  unsigned edits[3];
  Position first;
  Position second;
} Registry;

static void Apply(Simulation* sim, Registry* registry) {
  quorumkit_raft_sim_command command;
  quorumkit_raft_sim_status status;
  while ((status = quorumkit_raft_sim_next(sim, &command)) == QUORUMKIT_RAFT_SIM_OK) {
    assert(command.peer.id < 3);
    const unsigned edits = ++registry->edits[command.peer.id];
    assert(edits <= 2);

    const Position position = edits == 1 ? registry->first : registry->second;
    assert(command.position.index == position.index && command.position.term == position.term);
    assert(command.peer.group == position.group && command.position.group == position.group);
    assert(command.size == (edits == 1 ? sizeof(kBinary) : sizeof(kShirley)));
    assert(memcmp(command.data, edits == 1 ? kBinary : kShirley, command.size) == 0);
  }

  assert(status == QUORUMKIT_RAFT_SIM_EMPTY);
}

static uint64_t Crash(uint64_t seed) {
  Simulation* sim;
  assert(quorumkit_raft_sim_open(3, seed, &sim) == QUORUMKIT_RAFT_SIM_OK);
  Registry registry = {0};

  Peer first;
  assert(quorumkit_raft_sim_wait_for_leader(sim, 1, &first) == QUORUMKIT_RAFT_SIM_TIMED_OUT);
  assert(quorumkit_raft_sim_wait_for_leader(sim, kWait, &first) == QUORUMKIT_RAFT_SIM_OK);
  assert(quorumkit_raft_sim_submit(sim, first, kBinary, sizeof(kBinary), kWait, &registry.first) ==
         QUORUMKIT_RAFT_SIM_OK);
  assert(quorumkit_raft_sim_crash(sim, first) == QUORUMKIT_RAFT_SIM_NEEDS_APPLY);
  Apply(sim, &registry);
  assert(registry.edits[first.id] == 1);

  assert(quorumkit_raft_sim_crash(sim, first) == QUORUMKIT_RAFT_SIM_OK);
  // The disk survives. Count applications from zero again on replay.
  registry.edits[first.id] = 0;

  Peer next;
  assert(quorumkit_raft_sim_wait_for_leader(sim, kWait, &next) == QUORUMKIT_RAFT_SIM_OK);
  assert(next.id != first.id);
  Apply(sim, &registry);

  assert(quorumkit_raft_sim_read_with_quorum(sim, next, kWait) == QUORUMKIT_RAFT_SIM_OK);
  Apply(sim, &registry);
  assert(registry.edits[next.id] == 1);
  assert(quorumkit_raft_sim_submit(sim, next, kShirley, sizeof(kShirley), kWait, &registry.second) ==
         QUORUMKIT_RAFT_SIM_OK);
  Apply(sim, &registry);
  assert(registry.edits[next.id] == 2);

  Peer restarted;
  assert(quorumkit_raft_sim_restart(sim, first, &restarted) == QUORUMKIT_RAFT_SIM_OK);
  assert(restarted.id == first.id && restarted.generation != first.generation);
  assert(quorumkit_raft_sim_crash(sim, first) == QUORUMKIT_RAFT_SIM_INVALID);
  assert(quorumkit_raft_sim_restart(sim, first, &restarted) == QUORUMKIT_RAFT_SIM_INVALID);
  assert(quorumkit_raft_sim_read_at_least(sim, restarted, registry.second, kWait) == QUORUMKIT_RAFT_SIM_OK);
  Apply(sim, &registry);
  assert(registry.edits[first.id] == 2);
  assert(quorumkit_raft_sim_read_at_least(sim, restarted, registry.first, 1) == QUORUMKIT_RAFT_SIM_OK);

  Position wrong = registry.first;
  ++wrong.term;
  assert(quorumkit_raft_sim_read_at_least(sim, restarted, wrong, 1) == QUORUMKIT_RAFT_SIM_INVALID);
  quorumkit_raft_sim_close(sim);
  return 3 * first.id + next.id;
}

static void LateEdit(void) {
  Simulation* sim;
  assert(quorumkit_raft_sim_open(3, 42, &sim) == QUORUMKIT_RAFT_SIM_OK);
  Peer leader, other;
  assert(quorumkit_raft_sim_wait_for_leader(sim, kWait, &leader) == QUORUMKIT_RAFT_SIM_OK);
  assert(quorumkit_raft_sim_voter(sim, (leader.id + 1) % 3, &other) == QUORUMKIT_RAFT_SIM_OK);

  Position position = {0};
  assert(quorumkit_raft_sim_submit(sim, other, NULL, 0, kWait, &position) == QUORUMKIT_RAFT_SIM_NOT_LEADER);
  assert(quorumkit_raft_sim_submit(sim, leader, NULL, 0, 1, &position) == QUORUMKIT_RAFT_SIM_UNKNOWN);
  assert(position.index == 0);

  uint64_t packets;
  assert(quorumkit_raft_sim_in_flight(sim, NULL) == QUORUMKIT_RAFT_SIM_INVALID);
  assert(quorumkit_raft_sim_in_flight(sim, &packets) == QUORUMKIT_RAFT_SIM_OK && packets > 0);

  // The first reply takes at least two ticks. A later read can see the
  // edit even though no receipt came back. A zero-byte command counts.
  assert(quorumkit_raft_sim_read_with_quorum(sim, leader, kWait) == QUORUMKIT_RAFT_SIM_OK);
  quorumkit_raft_sim_command command;
  unsigned applied = 0;
  while (quorumkit_raft_sim_next(sim, &command) == QUORUMKIT_RAFT_SIM_OK) {
    assert(command.size == 0);
    applied += command.peer.id == leader.id;
  }
  assert(applied == 1);

  assert(quorumkit_raft_sim_crash(sim, other) == QUORUMKIT_RAFT_SIM_OK);
  assert(quorumkit_raft_sim_crash(sim, leader) == QUORUMKIT_RAFT_SIM_OK);
  assert(quorumkit_raft_sim_wait_for_leader(sim, kWait, &leader) == QUORUMKIT_RAFT_SIM_TIMED_OUT);
  quorumkit_raft_sim_close(sim);
}

static void LostMajority(void) {
  Simulation* sim;
  assert(quorumkit_raft_sim_open(3, 17, &sim) == QUORUMKIT_RAFT_SIM_OK);
  Peer leader;
  assert(quorumkit_raft_sim_wait_for_leader(sim, kWait, &leader) == QUORUMKIT_RAFT_SIM_OK);

  for (uint64_t id = 0; id < 3; ++id) {
    if (id != leader.id) {
      Peer follower;
      assert(quorumkit_raft_sim_voter(sim, id, &follower) == QUORUMKIT_RAFT_SIM_OK);
      assert(quorumkit_raft_sim_crash(sim, follower) == QUORUMKIT_RAFT_SIM_OK);
    }
  }

  // A delayed reply from the election cannot confirm this read.
  assert(quorumkit_raft_sim_read_with_quorum(sim, leader, 100) == QUORUMKIT_RAFT_SIM_TIMED_OUT);
  Position receipt;
  assert(quorumkit_raft_sim_submit(sim, leader, NULL, 0, 100, &receipt) == QUORUMKIT_RAFT_SIM_UNKNOWN);
  assert(quorumkit_raft_sim_read_with_quorum(sim, leader, kWait) == QUORUMKIT_RAFT_SIM_NOT_LEADER);
  assert(quorumkit_raft_sim_submit(sim, leader, NULL, 0, kWait, &receipt) == QUORUMKIT_RAFT_SIM_NOT_LEADER);
  quorumkit_raft_sim_close(sim);
}

static void SeparateGroups(void) {
  Simulation *registry, *archive;
  assert(quorumkit_raft_sim_open(0, 0, &registry) == QUORUMKIT_RAFT_SIM_INVALID);
  assert(quorumkit_raft_sim_open(65, 0, &registry) == QUORUMKIT_RAFT_SIM_INVALID);
  assert(quorumkit_raft_sim_open(1, 0, &registry) == QUORUMKIT_RAFT_SIM_OK);
  assert(quorumkit_raft_sim_open(1, 0, &archive) == QUORUMKIT_RAFT_SIM_OK);

  Peer leader, other;
  assert(quorumkit_raft_sim_wait_for_leader(registry, kWait, &leader) == QUORUMKIT_RAFT_SIM_OK);
  assert(quorumkit_raft_sim_wait_for_leader(archive, kWait, &other) == QUORUMKIT_RAFT_SIM_OK);
  assert(quorumkit_raft_sim_crash(registry, other) == QUORUMKIT_RAFT_SIM_INVALID);

  uint8_t maximum[65536] = {42};
  Position position;
  assert(quorumkit_raft_sim_submit(registry, leader, maximum, sizeof(maximum) + 1, 1, &position) ==
         QUORUMKIT_RAFT_SIM_INVALID);
  assert(quorumkit_raft_sim_submit(registry, leader, maximum, sizeof(maximum), 1, &position) == QUORUMKIT_RAFT_SIM_OK);
  maximum[0] = 0;

  quorumkit_raft_sim_command command;
  assert(quorumkit_raft_sim_next(registry, &command) == QUORUMKIT_RAFT_SIM_OK);
  assert(command.size == sizeof(maximum) && command.data[0] == 42);
  assert(quorumkit_raft_sim_next(registry, &command) == QUORUMKIT_RAFT_SIM_EMPTY);
  quorumkit_raft_sim_close(registry);

  assert(quorumkit_raft_sim_read_at_least(archive, other, position, 1) == QUORUMKIT_RAFT_SIM_INVALID);
  assert(quorumkit_raft_sim_read_with_quorum(archive, other, 1) == QUORUMKIT_RAFT_SIM_OK);
  quorumkit_raft_sim_close(archive);
}

int main(void) {
  for (uint64_t seed = 0; seed < 32; ++seed) {
    const uint64_t leaders = Crash(seed);
    assert(Crash(seed) == leaders);
  }

  LateEdit();
  LostMajority();
  SeparateGroups();
}
