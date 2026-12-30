// When does this voter put Steve on the sign for file 1042?
#include "quorumkit/raft/peer.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static uint64_t Now(void) {
  struct timespec now;
  if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) {
    perror("clock_gettime");
    exit(EXIT_FAILURE);
  }

  return (uint64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

// When can B answer A? Apply every command before asking for the next
// effect. Reaching EMPTY lets the driver send the reply.
static bool Drain(quorumkit_raft_peer* peer, char sign[32]) {
  quorumkit_raft_effect effect;
  quorumkit_raft_peer_result result;
  while ((result = quorumkit_raft_peer_next(peer, &effect)) == QUORUMKIT_RAFT_PEER_OK) {
    if (effect.kind != QUORUMKIT_RAFT_APPLY || !effect.bytes.size || effect.bytes.size >= 32) {
      return false;
    }

    // The next call to peer_next can reuse these bytes.
    memcpy(sign, effect.bytes.data, effect.bytes.size);
    sign[effect.bytes.size] = '\0';
  }

  return result == QUORUMKIT_RAFT_PEER_EMPTY;
}

static bool Step(quorumkit_raft_peer* peer, char sign[32]) {
  return quorumkit_raft_peer_wait(peer, Now(), 50) == QUORUMKIT_RAFT_PEER_OK &&
         quorumkit_raft_peer_step(peer, Now()) == QUORUMKIT_RAFT_PEER_OK && Drain(peer, sign);
}

static int Run(quorumkit_raft_peer* peer, const char* local, const char* keys, const char* running) {
  char sign[32] = "Dave";

  if (!Drain(peer, sign) || quorumkit_raft_peer_connect(peer, keys, 500) != QUORUMKIT_RAFT_PEER_OK) {
    return 1;
  }

  quorumkit_raft_log_position proposal = {0};
  while (strcmp(sign, "Dave") == 0) {
    // A failed start can leave this voter waiting for a majority.
    if (access(running, F_OK) != 0) {
      return 1;
    }

    quorumkit_raft_peer_view status;
    if (quorumkit_raft_peer_inspect(peer, &status) != QUORUMKIT_RAFT_PEER_OK) {
      return 1;
    }

    if (status.leader_ready && !proposal.index) {
      const uint8_t name[] = "Steve";
      const quorumkit_raft_bytes correction = {name, sizeof(name) - 1};
      const quorumkit_raft_peer_result result =
          quorumkit_raft_peer_submit(peer, Now(), status.term, correction, &proposal);

      if (!Drain(peer, sign) || result != QUORUMKIT_RAFT_PEER_OK) {
        return 1;
      }
    }

    if (!Step(peer, sign)) {
      return 1;
    }
  }

  if (printf("%s: %s\n", local, sign) < 0 || fflush(stdout) == EOF) {
    return 1;
  }

  // The other offices may still need this voter to learn the commit.
  while (access(running, F_OK) == 0) {
    if (!Step(peer, sign)) {
      return 1;
    }
  }

  return 0;
}

int main(int argc, char** argv) {
  if (argc != 5) {
    return 1;
  }

  const char* voters[] = {"a", "b", "c"};
  quorumkit_raft_peer* peer;
  const quorumkit_raft_peer_options options = {"registry",  argv[1], argv[2], QUORUMKIT_RAFT_BOOTSTRAP,
                                               {voters, 3}, NULL};
  if (quorumkit_raft_peer_open(&options, Now(), &peer) != QUORUMKIT_RAFT_PEER_OK) {
    return 1;
  }

  int result = Run(peer, argv[1], argv[3], argv[4]);
  quorumkit_raft_peer_close(peer);
  return result;
}
