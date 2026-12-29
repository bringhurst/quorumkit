---
sidebar_label: C
description: Elect one Raft voter in C, then start three processes and check the name each one applied.
---

import RaftSdk from '@site/src/components/RaftSdk.mdx'
import VoterKeys from '@site/src/components/VoterKeys.mdx'
import StopVoters from '@site/src/components/StopVoters.mdx'

# C: Rename the Moon with Raft

Ada pays to rename the Moon *Steve*. A takes the order. B has a copy
on disk. Can B put Steve on the sign yet?

## Getting started

<RaftSdk />

Build the [C examples][examples] against that SDK:

```sh
cmake -S api/c/examples/raft -B build/shop-c -DCMAKE_PREFIX_PATH="$PWD/build/sdk"
cmake --build build/shop-c
```

## One voter on one machine

Start with A alone. [moon.c][moon] opens a one-voter simulation with
seed 42. It gives the election and the sale ten seconds each on a
virtual clock. Does the election put a name on the sign?

```c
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
```

```sh
./build/shop-c/moon_c
```

```text
Before: Moon
After: Steve
```

A votes for itself. Its [opening entry](../tutorials/first-replica.md#hang-on-two)
has no command, so the first `next` returns `EMPTY`. A can commit Ada's
order on its own. The program checks the voter, term, index and bytes
before changing the sign. Closing the simulation discards the log.

## Three voters in separate processes

Now a candidate needs another vote. In [peer.c][peer], each process opens
one voter and connects it to the others over TLS. `Step` reads the clock
before and after the wait. What happens if B learns of a commit during
that wait?

```c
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
  char sign[32] = "Moon";
  if (!Drain(peer, sign) || quorumkit_raft_peer_connect(peer, keys, 500) != QUORUMKIT_RAFT_PEER_OK) {
    return 1;
  }

  quorumkit_raft_log_position proposal = {0};
  while (strcmp(sign, "Moon") == 0) {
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
      const quorumkit_raft_bytes order = {name, sizeof(name) - 1};
      const quorumkit_raft_peer_result result = quorumkit_raft_peer_submit(peer, Now(), status.term, order, &proposal);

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
  if (quorumkit_raft_peer_create("moon", argv[1], argv[2], voters, 3, Now(), &peer) != QUORUMKIT_RAFT_PEER_OK) {
    return 1;
  }

  int result = Run(peer, argv[1], argv[3], argv[4]);
  quorumkit_raft_peer_close(peer);
  return result;
}
```

<VoterKeys />

```sh
./build/shop-c/peer_c a "$shop/log-a" "$shop/a" "$shop/running" & a=$!
./build/shop-c/peer_c b "$shop/log-b" "$shop/b" "$shop/running" & b=$!
./build/shop-c/peer_c c "$shop/log-c" "$shop/c" "$shop/running" & c=$!
```

```text
a: Steve
b: Steve
c: Steve
```

Suppose A wins. B can save Steve and reply to A before it knows the
order committed. B changes its sign on `QUORUMKIT_RAFT_APPLY` once it
learns of the commit.

<StopVoters />

## Use the library in your own program

Link your C11 target to `QuorumKit::RaftSimulation` for the first
example or `QuorumKit::RaftPeer` for the second. [Enroll each voter](../raft/processes.md#connect-a-voter-over-tls)
and keep it on its opening thread. [The peer API][header] also lets you
deliver requests and replies through your own authenticated transport.
Create each directory once. Use `quorumkit_raft_peer_reopen` after a
restart. Stop if recovery fails.

<span id="run-the-vote"></span>
<span id="use-the-rule-in-your-own-program"></span>

Can B vote twice after a restart? [Run the vote](../raft/vote.md) and
try giving B the wrong term and vote.

Is the printer down? [Run two SWIM detectors in C](../swim/c.md) and
check how late the observer ran its timer.

[examples]: https://github.com/bringhurst/quorumkit/tree/master/api/c/examples/raft
[moon]: https://github.com/bringhurst/quorumkit/blob/master/api/c/examples/raft/moon.c
[peer]: https://github.com/bringhurst/quorumkit/blob/master/api/c/examples/raft/peer.c
[header]: https://github.com/bringhurst/quorumkit/blob/master/api/c/include/quorumkit/raft/peer.h
