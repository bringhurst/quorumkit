#include <string.h>

#include "pipes.h"

static int Run(quorumkit_raft_peer* peer, const char* local) {
  shop_pipes pipes = {0};
  uint8_t sign[32] = "Moon";

  for (;;) {
    const shop_event event = shop_wait(&pipes, peer);

    if (event.kind == SHOP_LEADER) {
      const uint8_t name[] = "Steve";
      const quorumkit_raft_bytes order = {name, sizeof(name) - 1};
      quorumkit_raft_log_position position;

      if (quorumkit_raft_peer_submit(peer, shop_now(), event.term, order, &position) != QUORUMKIT_RAFT_PEER_OK) {
        return 1;
      }
    } else if (event.kind == SHOP_APPLY) {
      if (event.command.size > sizeof(sign)) {
        return 1;
      }

      memcpy(sign, event.command.data, event.command.size);

      if (!shop_report(local, (quorumkit_raft_bytes){sign, event.command.size})) {
        return 1;
      }
    } else {
      return event.kind == SHOP_STOP ? 0 : 1;
    }
  }
}

int main(int argc, char** argv) {
  if (argc != 3) {
    return 1;
  }

  const char* voters[] = {"a", "b", "c"};
  quorumkit_raft_peer* peer;
  if (quorumkit_raft_peer_create("moon", argv[1], argv[2], voters, 3, shop_now(), &peer) != QUORUMKIT_RAFT_PEER_OK) {
    return 1;
  }

  int result = Run(peer, argv[1]);
  quorumkit_raft_peer_close(peer);
  return result;
}
