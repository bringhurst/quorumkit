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

static void Apply(Simulation* sim, Registry* registry, quorumkit_raft_sim_status status,
                  quorumkit_raft_sim_result* result) {
  quorumkit_raft_sim_event command;
  while (status == QUORUMKIT_RAFT_SIM_NEEDS_APPLY) {
    assert(quorumkit_raft_sim_pending(sim, &command) == QUORUMKIT_RAFT_SIM_OK);
    assert(command.kind == QUORUMKIT_RAFT_SIM_APPLY && command.peer.id < 3);
    const unsigned edits = ++registry->edits[command.peer.id];
    assert(edits <= 2);

    Position* record = edits == 1 ? &registry->first : &registry->second;
    if (command.submitted) {
      assert(record->index == 0);
      *record = command.position;
    }
    const Position position = *record;
    assert(command.position.index == position.index && command.position.term == position.term);
    assert(command.peer.group == position.group && command.position.group == position.group);
    assert(command.size == (edits == 1 ? sizeof(kBinary) : sizeof(kShirley)));
    assert(memcmp(command.data, edits == 1 ? kBinary : kShirley, command.size) == 0);
    status = quorumkit_raft_sim_finish(sim, command.ticket, result);
  }

  assert(status == QUORUMKIT_RAFT_SIM_OK);
  assert(quorumkit_raft_sim_pending(sim, &command) == QUORUMKIT_RAFT_SIM_EMPTY);
}

static uint64_t Crash(uint64_t seed) {
  Simulation* sim;
  assert(quorumkit_raft_sim_open(3, seed, &sim) == QUORUMKIT_RAFT_SIM_OK);
  Registry registry = {0};

  Peer first;
  assert(quorumkit_raft_sim_wait_for_leader(sim, 1, &first) == QUORUMKIT_RAFT_SIM_TIMED_OUT);
  assert(quorumkit_raft_sim_wait_for_leader(sim, kWait, &first) == QUORUMKIT_RAFT_SIM_OK);
  quorumkit_raft_sim_result result = {0};
  const quorumkit_raft_sim_status status =
      quorumkit_raft_sim_submit(sim, first, kBinary, sizeof(kBinary), kWait, &registry.first);
  assert(status == QUORUMKIT_RAFT_SIM_NEEDS_APPLY && registry.first.index == 0);
  assert(quorumkit_raft_sim_crash(sim, first) == QUORUMKIT_RAFT_SIM_NEEDS_APPLY);
  Apply(sim, &registry, status, &result);
  assert(registry.edits[first.id] == 1 && result.position.index == registry.first.index);

  assert(quorumkit_raft_sim_crash(sim, first) == QUORUMKIT_RAFT_SIM_OK);
  // The disk survives. Count applications from zero again on replay.
  registry.edits[first.id] = 0;

  Apply(sim, &registry, quorumkit_raft_sim_wait_for_leader(sim, kWait, &result.peer), &result);
  const Peer next = result.peer;
  assert(next.id != first.id);

  Apply(sim, &registry, quorumkit_raft_sim_read_with_quorum(sim, next, kWait), &result);
  assert(registry.edits[next.id] == 1);
  Apply(sim, &registry, quorumkit_raft_sim_submit(sim, next, kShirley, sizeof(kShirley), kWait, &registry.second),
        &result);
  assert(registry.edits[next.id] == 2 && result.position.index == registry.second.index);

  Peer restarted;
  assert(quorumkit_raft_sim_restart(sim, first, &restarted) == QUORUMKIT_RAFT_SIM_OK);
  assert(restarted.id == first.id && restarted.generation != first.generation);
  assert(quorumkit_raft_sim_crash(sim, first) == QUORUMKIT_RAFT_SIM_INVALID);
  assert(quorumkit_raft_sim_restart(sim, first, &restarted) == QUORUMKIT_RAFT_SIM_INVALID);
  Apply(sim, &registry, quorumkit_raft_sim_read_at_least(sim, restarted, registry.second, kWait), &result);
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
  quorumkit_raft_sim_event command;
  unsigned applied = 0;
  quorumkit_raft_sim_status status = quorumkit_raft_sim_read_with_quorum(sim, leader, kWait);
  while (status == QUORUMKIT_RAFT_SIM_NEEDS_APPLY) {
    assert(quorumkit_raft_sim_pending(sim, &command) == QUORUMKIT_RAFT_SIM_OK);
    assert(command.size == 0 && !command.submitted);
    applied += command.peer.id == leader.id;
    quorumkit_raft_sim_result result;
    status = quorumkit_raft_sim_finish(sim, command.ticket, &result);
  }
  assert(status == QUORUMKIT_RAFT_SIM_OK && applied == 1);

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
  assert(quorumkit_raft_sim_submit(registry, leader, maximum, sizeof(maximum), 1, &position) ==
         QUORUMKIT_RAFT_SIM_NEEDS_APPLY);
  maximum[0] = 0;

  quorumkit_raft_sim_event command;
  assert(quorumkit_raft_sim_pending(registry, &command) == QUORUMKIT_RAFT_SIM_OK);
  assert(command.size == sizeof(maximum) && command.data[0] == 42 && command.submitted);
  quorumkit_raft_sim_result result = {0};
  assert(quorumkit_raft_sim_finish(archive, command.ticket, &result) == QUORUMKIT_RAFT_SIM_INVALID);
  assert(quorumkit_raft_sim_finish(registry, command.ticket, NULL) == QUORUMKIT_RAFT_SIM_INVALID);
  assert(quorumkit_raft_sim_finish(registry, command.ticket, &result) == QUORUMKIT_RAFT_SIM_OK);
  position = result.position;
  assert(quorumkit_raft_sim_finish(registry, command.ticket, &result) == QUORUMKIT_RAFT_SIM_INVALID);
  assert(quorumkit_raft_sim_pending(registry, &command) == QUORUMKIT_RAFT_SIM_EMPTY);
  quorumkit_raft_sim_close(registry);

  assert(quorumkit_raft_sim_read_at_least(archive, other, position, 1) == QUORUMKIT_RAFT_SIM_INVALID);
  assert(quorumkit_raft_sim_read_with_quorum(archive, other, 1) == QUORUMKIT_RAFT_SIM_OK);
  quorumkit_raft_sim_close(archive);
}

static void Restore(void) {
  Simulation* sim;
  assert(quorumkit_raft_sim_open(1, 42, &sim) == QUORUMKIT_RAFT_SIM_OK);
  Peer leader;
  assert(quorumkit_raft_sim_wait_for_leader(sim, kWait, &leader) == QUORUMKIT_RAFT_SIM_OK);
  Position position = {0};
  assert(quorumkit_raft_sim_submit(sim, leader, kBinary, sizeof(kBinary), kWait, &position) ==
         QUORUMKIT_RAFT_SIM_NEEDS_APPLY);
  quorumkit_raft_sim_event event;
  assert(quorumkit_raft_sim_pending(sim, &event) == QUORUMKIT_RAFT_SIM_OK && event.submitted);
  assert(quorumkit_raft_sim_save(sim, leader, NULL, 0) == QUORUMKIT_RAFT_SIM_NEEDS_APPLY);
  quorumkit_raft_sim_result result = {0};
  assert(quorumkit_raft_sim_finish(sim, event.ticket, &result) == QUORUMKIT_RAFT_SIM_OK);
  position = result.position;

  uint8_t image[] = {7, 0, 41, 7};
  assert(quorumkit_raft_sim_save(sim, leader, image, 64 * 1024 * 1024 + 1) == QUORUMKIT_RAFT_SIM_INVALID);
  assert(quorumkit_raft_sim_save(sim, leader, image, sizeof(image)) == QUORUMKIT_RAFT_SIM_OK);
  image[0] = 0;
  assert(quorumkit_raft_sim_save(sim, leader, NULL, 0) == QUORUMKIT_RAFT_SIM_INVALID);
  assert(quorumkit_raft_sim_crash(sim, leader) == QUORUMKIT_RAFT_SIM_OK);

  Peer opened = {0};
  assert(quorumkit_raft_sim_restart(sim, leader, &opened) == QUORUMKIT_RAFT_SIM_NEEDS_APPLY);
  assert(!opened.generation && quorumkit_raft_sim_pending(sim, &event) == QUORUMKIT_RAFT_SIM_OK);
  assert(event.kind == QUORUMKIT_RAFT_SIM_VALIDATE && !event.submitted && event.position.index == position.index);
  assert(event.size == sizeof(image) && event.data[0] == 7 && event.data[2] == 41);
  const uint64_t validation = event.ticket;
  assert(quorumkit_raft_sim_finish(sim, validation, &result) == QUORUMKIT_RAFT_SIM_NEEDS_APPLY);
  assert(result.position.index == position.index);
  assert(quorumkit_raft_sim_pending(sim, &event) == QUORUMKIT_RAFT_SIM_OK);
  assert(event.kind == QUORUMKIT_RAFT_SIM_ACTIVATE && event.size == 0 && event.ticket != validation);
  assert(quorumkit_raft_sim_finish(sim, validation, &result) == QUORUMKIT_RAFT_SIM_INVALID);
  assert(quorumkit_raft_sim_finish(sim, event.ticket, &result) == QUORUMKIT_RAFT_SIM_OK);
  assert(result.peer.generation == leader.generation + 1);
  assert(quorumkit_raft_sim_read_at_least(sim, result.peer, position, 1) == QUORUMKIT_RAFT_SIM_OK);
  quorumkit_raft_sim_close(sim);
}

int main(void) {
  Restore();
  for (uint64_t seed = 0; seed < 32; ++seed) {
    const uint64_t leaders = Crash(seed);
    assert(Crash(seed) == leaders);
  }

  LateEdit();
  LostMajority();
  SeparateGroups();
}
