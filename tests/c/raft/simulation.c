#include "quorumkit/raft/simulation.h"

#include <assert.h>
#include <string.h>

// A customer buys Steve and the leader dies. Will the next cashier
// put Steve on Bo's receipt? Check each voter's application stream,
// including the replay when the first cashier comes back.
typedef quorumkit_raft_simulation Simulation;
typedef quorumkit_raft_sim_peer Peer;
typedef quorumkit_raft_sim_position Position;

enum { kWait = 10000 };
static const uint8_t kSteve[] = {'S', 0, 255};
static const uint8_t kShirley[] = "Shirley";

typedef struct {
  unsigned orders[3];
  Position first;
  Position second;
} Shop;

static void Apply(Simulation* sim, Shop* shop) {
  quorumkit_raft_sim_command command;
  quorumkit_raft_sim_status status;
  while ((status = quorumkit_raft_sim_next(sim, &command)) == QUORUMKIT_RAFT_SIM_OK) {
    assert(command.peer.id < 3);
    const unsigned orders = ++shop->orders[command.peer.id];
    assert(orders <= 2);

    const Position sale = orders == 1 ? shop->first : shop->second;
    assert(command.position.index == sale.index && command.position.term == sale.term);
    assert(command.peer.group == sale.group && command.position.group == sale.group);
    assert(command.size == (orders == 1 ? sizeof(kSteve) : sizeof(kShirley)));
    assert(memcmp(command.data, orders == 1 ? kSteve : kShirley, command.size) == 0);
  }

  assert(status == QUORUMKIT_RAFT_SIM_EMPTY);
}

static uint64_t Crash(uint64_t seed) {
  Simulation* sim;
  assert(quorumkit_raft_sim_open(3, seed, &sim) == QUORUMKIT_RAFT_SIM_OK);
  Shop shop = {0};

  Peer first;
  assert(quorumkit_raft_sim_wait_for_leader(sim, 1, &first) == QUORUMKIT_RAFT_SIM_TIMED_OUT);
  assert(quorumkit_raft_sim_wait_for_leader(sim, kWait, &first) == QUORUMKIT_RAFT_SIM_OK);
  assert(quorumkit_raft_sim_submit(sim, first, kSteve, sizeof(kSteve), kWait, &shop.first) == QUORUMKIT_RAFT_SIM_OK);
  assert(quorumkit_raft_sim_crash(sim, first) == QUORUMKIT_RAFT_SIM_NEEDS_APPLY);
  Apply(sim, &shop);
  assert(shop.orders[first.id] == 1);

  assert(quorumkit_raft_sim_crash(sim, first) == QUORUMKIT_RAFT_SIM_OK);
  shop.orders[first.id] = 0;
  Peer next;
  assert(quorumkit_raft_sim_wait_for_leader(sim, kWait, &next) == QUORUMKIT_RAFT_SIM_OK);
  assert(next.id != first.id);
  Apply(sim, &shop);

  assert(quorumkit_raft_sim_read_with_quorum(sim, next, kWait) == QUORUMKIT_RAFT_SIM_OK);
  Apply(sim, &shop);
  assert(shop.orders[next.id] == 1);
  assert(quorumkit_raft_sim_submit(sim, next, kShirley, sizeof(kShirley), kWait, &shop.second) ==
         QUORUMKIT_RAFT_SIM_OK);
  Apply(sim, &shop);
  assert(shop.orders[next.id] == 2);

  Peer restarted;
  assert(quorumkit_raft_sim_restart(sim, first, &restarted) == QUORUMKIT_RAFT_SIM_OK);
  assert(restarted.id == first.id && restarted.generation != first.generation);
  assert(quorumkit_raft_sim_crash(sim, first) == QUORUMKIT_RAFT_SIM_INVALID);
  assert(quorumkit_raft_sim_restart(sim, first, &restarted) == QUORUMKIT_RAFT_SIM_INVALID);
  assert(quorumkit_raft_sim_read_at_least(sim, restarted, shop.second, kWait) == QUORUMKIT_RAFT_SIM_OK);
  Apply(sim, &shop);
  assert(shop.orders[first.id] == 2);
  assert(quorumkit_raft_sim_read_at_least(sim, restarted, shop.first, 1) == QUORUMKIT_RAFT_SIM_OK);

  Position wrong = shop.first;
  ++wrong.term;
  assert(quorumkit_raft_sim_read_at_least(sim, restarted, wrong, 1) == QUORUMKIT_RAFT_SIM_INVALID);
  quorumkit_raft_sim_close(sim);
  return 3 * first.id + next.id;
}

static void LateSale(void) {
  Simulation* sim;
  assert(quorumkit_raft_sim_open(3, 42, &sim) == QUORUMKIT_RAFT_SIM_OK);
  Peer leader, other;
  assert(quorumkit_raft_sim_wait_for_leader(sim, kWait, &leader) == QUORUMKIT_RAFT_SIM_OK);
  assert(quorumkit_raft_sim_voter(sim, (leader.id + 1) % 3, &other) == QUORUMKIT_RAFT_SIM_OK);

  Position sale = {0};
  assert(quorumkit_raft_sim_submit(sim, other, NULL, 0, kWait, &sale) == QUORUMKIT_RAFT_SIM_NOT_LEADER);
  assert(quorumkit_raft_sim_submit(sim, leader, NULL, 0, 1, &sale) == QUORUMKIT_RAFT_SIM_UNKNOWN);
  assert(sale.index == 0);

  // The first reply takes at least two ticks. A later read can see the
  // sale even though no receipt came back. This order has zero bytes.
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
  Simulation *shop, *returns;
  assert(quorumkit_raft_sim_open(0, 0, &shop) == QUORUMKIT_RAFT_SIM_INVALID);
  assert(quorumkit_raft_sim_open(65, 0, &shop) == QUORUMKIT_RAFT_SIM_INVALID);
  assert(quorumkit_raft_sim_open(1, 0, &shop) == QUORUMKIT_RAFT_SIM_OK);
  assert(quorumkit_raft_sim_open(1, 0, &returns) == QUORUMKIT_RAFT_SIM_OK);

  Peer leader, other;
  assert(quorumkit_raft_sim_wait_for_leader(shop, kWait, &leader) == QUORUMKIT_RAFT_SIM_OK);
  assert(quorumkit_raft_sim_wait_for_leader(returns, kWait, &other) == QUORUMKIT_RAFT_SIM_OK);
  assert(quorumkit_raft_sim_crash(shop, other) == QUORUMKIT_RAFT_SIM_INVALID);

  uint8_t maximum[65536] = {42};
  Position sale;
  assert(quorumkit_raft_sim_submit(shop, leader, maximum, sizeof(maximum) + 1, 1, &sale) == QUORUMKIT_RAFT_SIM_INVALID);
  assert(quorumkit_raft_sim_submit(shop, leader, maximum, sizeof(maximum), 1, &sale) == QUORUMKIT_RAFT_SIM_OK);
  maximum[0] = 0;

  quorumkit_raft_sim_command command;
  assert(quorumkit_raft_sim_next(shop, &command) == QUORUMKIT_RAFT_SIM_OK);
  assert(command.size == sizeof(maximum) && command.data[0] == 42);
  assert(quorumkit_raft_sim_next(shop, &command) == QUORUMKIT_RAFT_SIM_EMPTY);
  quorumkit_raft_sim_close(shop);

  assert(quorumkit_raft_sim_read_at_least(returns, other, sale, 1) == QUORUMKIT_RAFT_SIM_INVALID);
  assert(quorumkit_raft_sim_read_with_quorum(returns, other, 1) == QUORUMKIT_RAFT_SIM_OK);
  quorumkit_raft_sim_close(returns);
}

int main(void) {
  for (uint64_t seed = 0; seed < 32; ++seed) {
    const uint64_t leaders = Crash(seed);
    assert(Crash(seed) == leaders);
  }

  LateSale();
  LostMajority();
  SeparateGroups();
}
