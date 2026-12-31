---
sidebar_label: C
description: Elect one Raft voter in C, then start three processes and check the name each one applied.
---

import RaftSdk from '@site/src/components/RaftSdk.mdx'
import VoterKeys from '@site/src/components/VoterKeys.mdx'
import StopVoters from '@site/src/components/StopVoters.mdx'

# C: Correct a Registry entry with Raft

According to file 1042, Dave is a goose. Dave is the inspector who
filled in the form. Alice sends a correction to the National Goose
Registry, where three computers keep a copy of the name.

B has the new name, *Steve*, on disk. Can it put Steve on the sign yet?

## Getting started

<RaftSdk />

Build the [C examples][examples] against that SDK:

```sh
cmake -S api/c/examples/raft -B build/registry-c -DCMAKE_PREFIX_PATH="$PWD/build/sdk"
cmake --build build/registry-c
```

## One voter on one machine

Start with A alone so you can see exactly when the sign changes.
[correction.c][correction] runs a simulation with seed 42 and gives
the election and the correction ten seconds each on a virtual clock.
Which call tells A to take Dave's name down?

```c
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
```

```sh
./build/registry-c/correction_c
```

```text
Before: Dave
After: Steve
```

A votes for itself. Its [opening entry](../tutorials/first-replica.md#hang-on-two)
has no command. A commits Alice's correction on its own. `submit`
returns `NEEDS_APPLY`. Read the event with `pending`, change the sign
and pass the ticket to `finish`. Now Alice has a reply.

A larger group can deliver several commands during one call. Repeat
`pending` and `finish` while the status is `NEEDS_APPLY`. Save the
result of the command marked `submitted`. A successful `finish` gives
its position. Each ticket works once. Close the group if a callback fails.

`quorumkit_raft_sim_save` copies the current state of one voter. When
that voter restarts or another voter falls behind the cut, `VALIDATE`
asks the host to decode the image into a private copy. `ACTIVATE`
replaces the local state. Wait for the next committed position before
expecting later corrections to appear.

Closing the simulation discards the log. Let's give A two neighbors
and see what B needs to learn before it can change its sign.

## Three voters in separate processes

In [peer.c][peer], each process opens one voter and connects it to the
others over TLS. `Step` reads the clock on both sides of the wait so
that the voter can account for time spent waiting for a message.

```c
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
```

<VoterKeys />

```sh
./build/registry-c/peer_c a "$registry/log-a" "$registry/a" "$registry/running" & a=$!
./build/registry-c/peer_c b "$registry/log-b" "$registry/b" "$registry/running" & b=$!
./build/registry-c/peer_c c "$registry/log-c" "$registry/c" "$registry/running" & c=$!
```

```text
a: Steve
b: Steve
c: Steve
```

Suppose A wins. B can save Steve and reply to A while its sign still
says Dave. Once B learns that A committed the change, `Drain` gets a
`QUORUMKIT_RAFT_APPLY` for Steve. That's when B changes its sign.

<StopVoters />

## Use the library in your own program

Link your C11 target to `QuorumKit::RaftSimulation` for the first
example or `QuorumKit::RaftPeer` for the second. [Enroll each voter](../raft/processes.md#connect-a-voter-over-tls)
and keep it on its opening thread. [The peer API][header] also lets you
deliver requests and replies through your own authenticated transport.
Create each directory once. Set `start` to `QUORUMKIT_RAFT_REOPEN`
and `voters` to `{NULL, 0}` after a
restart. Stop if recovery fails.

<span id="run-the-vote"></span>
<span id="use-the-rule-in-your-own-program"></span>

Suppose A loses power just after replying to Alice. Can the voter still
showing Dave [win the election](../raft/index.md)? [Run B's vote in C](../raft/vote.md)
and see what it remembers after a restart.

Is the printer down? [Run two SWIM detectors in C](../swim/c.md) and
check how late the observer ran its timer.

[examples]: https://github.com/bringhurst/quorumkit/tree/master/api/c/examples/raft
[correction]: https://github.com/bringhurst/quorumkit/blob/master/api/c/examples/raft/correction.c
[peer]: https://github.com/bringhurst/quorumkit/blob/master/api/c/examples/raft/peer.c
[header]: https://github.com/bringhurst/quorumkit/blob/master/api/c/include/quorumkit/raft/peer.h
