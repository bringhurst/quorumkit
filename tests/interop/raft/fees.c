// Does the front desk count Alice's payment twice when it replays its disk?
#include <assert.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "quorumkit/raft/simulation.h"

typedef quorumkit_raft_simulation Group;
typedef quorumkit_raft_sim_peer Peer;
typedef quorumkit_raft_sim_position Position;

enum { kWait = 10000 };
static unsigned totals[3];

// The SDK can apply a payment on several voters in one call. Each
// starts at zero and decodes the same eight big-endian bytes.
static void Apply(Group* group) {
  quorumkit_raft_sim_command entry;
  quorumkit_raft_sim_status status;
  while ((status = quorumkit_raft_sim_next(group, &entry)) == QUORUMKIT_RAFT_SIM_OK) {
    assert(entry.peer.id < 3 && entry.size == 8 && !memcmp(entry.data, "\0\0\0\0\0\0\0", 7));
    const unsigned fee = entry.data[7];
    unsigned* total = &totals[entry.peer.id];
    printf("apply %u %u\n", *total, fee);
    *total += fee;
  }

  assert(status == QUORUMKIT_RAFT_SIM_EMPTY);
}

static Peer Leader(Group* group) {
  Peer leader;
  assert(quorumkit_raft_sim_wait_for_leader(group, kWait, &leader) == QUORUMKIT_RAFT_SIM_OK);
  Apply(group);
  return leader;
}

static Position Pay(Group* group, Peer leader, uint8_t fee) {
  const uint8_t bytes[8] = {0, 0, 0, 0, 0, 0, 0, fee};
  Position at;
  assert(quorumkit_raft_sim_submit(group, leader, bytes, sizeof(bytes), kWait, &at) == QUORUMKIT_RAFT_SIM_OK);
  Apply(group);
  assert(at.group == leader.group);
  printf("paid %" PRIu64 " %" PRIu64 " %" PRIu64 " %u\n", leader.id, at.term, at.index, totals[leader.id]);
  return at;
}

static void Read(Group* group, Peer peer, Position at, const char* label) {
  assert(quorumkit_raft_sim_read_at_least(group, peer, at, kWait) == QUORUMKIT_RAFT_SIM_OK);
  Apply(group);
  printf("%s %" PRIu64 " %u\n", label, peer.id, totals[peer.id]);
}

static void WaitForCopies(Group* group, Position at, uint64_t offline) {
  for (uint64_t id = 0; id < 3; ++id) {
    if (id == offline) continue;

    Peer peer;
    assert(quorumkit_raft_sim_voter(group, id, &peer) == QUORUMKIT_RAFT_SIM_OK);
    Read(group, peer, at, "seen");
  }
}

int main(void) {
  Group* group;
  assert(quorumkit_raft_sim_open(3, 42, &group) == QUORUMKIT_RAFT_SIM_OK);
  Peer early;
  assert(quorumkit_raft_sim_wait_for_leader(group, 1, &early) == QUORUMKIT_RAFT_SIM_TIMED_OUT);
  Apply(group);
  puts("leader timeout");

  const Peer front = Leader(group);
  const Position alice = Pay(group, front, 3);
  WaitForCopies(group, alice, UINT64_MAX);

  // A fresh read needs a round trip. Cut power after one hop at most.
  assert(quorumkit_raft_sim_read_with_quorum(group, front, 1) == QUORUMKIT_RAFT_SIM_TIMED_OUT);
  Apply(group);
  puts("read timeout");

  uint64_t before, after;
  assert(quorumkit_raft_sim_in_flight(group, &before) == QUORUMKIT_RAFT_SIM_OK && before > 0);
  assert(quorumkit_raft_sim_crash(group, front) == QUORUMKIT_RAFT_SIM_OK);
  totals[front.id] = 0;
  assert(quorumkit_raft_sim_in_flight(group, &after) == QUORUMKIT_RAFT_SIM_OK && after == before);
  printf("crash %" PRIu64 " in flight %" PRIu64 "\n", front.id, after);

  const Peer next = Leader(group);
  assert(quorumkit_raft_sim_read_with_quorum(group, next, kWait) == QUORUMKIT_RAFT_SIM_OK);
  Apply(group);
  printf("read %" PRIu64 " %u\n", next.id, totals[next.id]);
  const Position bob = Pay(group, next, 2);
  WaitForCopies(group, bob, front.id);

  Peer back;
  assert(quorumkit_raft_sim_restart(group, front, &back) == QUORUMKIT_RAFT_SIM_OK);
  Apply(group);
  Read(group, back, bob, "restart");
  quorumkit_raft_sim_close(group);
  return 0;
}
