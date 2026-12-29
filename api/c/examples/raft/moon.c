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

  char sign[32] = "Moon";
  const uint8_t name[] = "Steve";
  quorumkit_raft_sim_position sale;
  if (quorumkit_raft_sim_submit(shop, leader, name, sizeof(name) - 1, 10000, &sale) != QUORUMKIT_RAFT_SIM_OK) {
    return 1;
  }

  if (quorumkit_raft_sim_next(shop, &command) != QUORUMKIT_RAFT_SIM_OK || command.peer.id != leader.id ||
      command.position.term != sale.term || command.position.index != sale.index || command.size != sizeof(name) - 1 ||
      command.size >= sizeof(sign) || memcmp(command.data, name, command.size)) {
    return 1;
  }

  // Copy the command before asking the simulator for another one.
  printf("Before: %s\n", sign);
  memcpy(sign, command.data, command.size);
  sign[command.size] = '\0';
  printf("After: %s\n", sign);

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
