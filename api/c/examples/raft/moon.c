#include <stdio.h>
#include <string.h>

#include "quorumkit/raft/simulation.h"

static int Rename(quorumkit_raft_simulation* shop) {
  quorumkit_raft_sim_peer leader;
  if (quorumkit_raft_sim_wait_for_leader(shop, 10000, &leader) != QUORUMKIT_RAFT_SIM_OK) {
    return 1;
  }

  quorumkit_raft_sim_command command;
  if (quorumkit_raft_sim_next(shop, &command) != QUORUMKIT_RAFT_SIM_EMPTY) {
    return 1;
  }

  const uint8_t name[] = "Steve";
  quorumkit_raft_sim_position sale;
  if (quorumkit_raft_sim_submit(shop, leader, name, sizeof(name) - 1, 10000, &sale) != QUORUMKIT_RAFT_SIM_OK) {
    return 1;
  }

  if (quorumkit_raft_sim_next(shop, &command) != QUORUMKIT_RAFT_SIM_OK || command.peer.id != leader.id ||
      command.position.term != sale.term || command.position.index != sale.index || command.size != sizeof(name) - 1 ||
      memcmp(command.data, name, command.size)) {
    return 1;
  }

  printf("Moon: %.*s\n", (int)command.size, (const char*)command.data);
  return quorumkit_raft_sim_next(shop, &command) == QUORUMKIT_RAFT_SIM_EMPTY ? 0 : 1;
}

int main(void) {
  quorumkit_raft_simulation* shop;
  if (quorumkit_raft_sim_open(1, 42, &shop) != QUORUMKIT_RAFT_SIM_OK) {
    return 1;
  }

  int result = Rename(shop);
  quorumkit_raft_sim_close(shop);
  return result;
}
