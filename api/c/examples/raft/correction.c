#include <stdio.h>
#include <string.h>

#include "quorumkit/raft/simulation.h"

// Which name did Alice replace on file 1042?
static int Rename(quorumkit_raft_simulation* registry) {
  quorumkit_raft_sim_peer leader;
  if (quorumkit_raft_sim_wait_for_leader(registry, 10000, &leader) != QUORUMKIT_RAFT_SIM_OK) {
    return 1;
  }

  char sign[32] = "Dave";
  const uint8_t name[] = "Steve";
  quorumkit_raft_sim_result reply;
  const quorumkit_raft_sim_status status =
      quorumkit_raft_sim_submit(registry, leader, name, sizeof(name) - 1, 10000, &reply.position);
  if (status != QUORUMKIT_RAFT_SIM_NEEDS_APPLY) {
    return 1;
  }

  quorumkit_raft_sim_event command;
  if (quorumkit_raft_sim_pending(registry, &command) != QUORUMKIT_RAFT_SIM_OK || !command.submitted ||
      command.kind != QUORUMKIT_RAFT_SIM_APPLY || command.peer.id != leader.id || command.size != sizeof(name) - 1 ||
      command.size >= sizeof(sign) || memcmp(command.data, name, command.size)) {
    return 1;
  }

  // Finish ends the borrow of the command bytes.
  printf("Before: %s\n", sign);
  memcpy(sign, command.data, command.size);
  sign[command.size] = '\0';
  if (quorumkit_raft_sim_finish(registry, command.ticket, &reply) != QUORUMKIT_RAFT_SIM_OK ||
      command.position.term != reply.position.term || command.position.index != reply.position.index) {
    return 1;
  }

  printf("After: %s\n", sign);
  return 0;
}

int main(void) {
  quorumkit_raft_simulation* registry;
  if (quorumkit_raft_sim_open(1, 42, &registry) != QUORUMKIT_RAFT_SIM_OK) {
    return 1;
  }

  int result = Rename(registry);
  quorumkit_raft_sim_close(registry);
  return result;
}
