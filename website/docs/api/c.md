---
sidebar_label: C
description: Elect one Raft voter in C, then start three processes and check the name each one applied.
---

import RaftSdk from '@site/src/components/RaftSdk.mdx'

# C: When can B change the sign?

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
```

```sh
./build/shop-c/moon_c
```

```text
Moon: Steve
```

A votes for itself. Its [opening entry](../tutorials/first-replica.md#hang-on-two)
has no command, so the first `next` returns `EMPTY`. A can commit Ada's
order on its own. The program checks the voter, term, index and bytes
before printing the name. Closing the simulation discards the log.

## Three voters in separate processes

Now a candidate needs another vote. In [peer.c][peer], each process opens a voter
with its own directory. [pipes.h][pipes] connects it to the other two.
`shop_wait` drives the clock and handles messages. It returns `SHOP_LEADER`
when this voter can take Ada's order. What event does B wait for?

```c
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
```

The [launcher](../raft/processes.md) starts `peer_c` three times. It
passes each process its name (`argv[1]`) and directory (`argv[2]`).
They share one machine and lose power together.

```sh
python3 api/python/examples/cluster.py ./build/shop-c/peer_c
```

```text
a: Steve
b: Steve
c: Steve
```

Suppose A wins. B can save Steve and reply to A before it knows the
order committed. B changes its sign on `SHOP_APPLY`, once it learns
of the commit. The launcher waits for all three signs, stops the
processes and removes the temporary logs.

## Use the library in your own program

Link your C11 target to `QuorumKit::RaftSimulation` for the first
example or `QuorumKit::RaftPeer` for the second. Read [pipes.c][loop]
alongside [the peer API][header] to see how a host checks each sender,
applies commands and replies. Keep a voter on its opening thread.
Create each directory once. Use `quorumkit_raft_peer_reopen` after a
restart. Stop if recovery fails.

<span id="run-the-vote"></span>
<span id="use-the-rule-in-your-own-program"></span>

Can B vote twice after a restart? [Run the vote](../raft/vote.md) and
try giving B the wrong term and vote.

[examples]: https://github.com/bringhurst/quorumkit/tree/master/api/c/examples/raft
[moon]: https://github.com/bringhurst/quorumkit/blob/master/api/c/examples/raft/moon.c
[peer]: https://github.com/bringhurst/quorumkit/blob/master/api/c/examples/raft/peer.c
[pipes]: https://github.com/bringhurst/quorumkit/blob/master/api/c/examples/raft/pipes.h
[loop]: https://github.com/bringhurst/quorumkit/blob/master/api/c/examples/raft/pipes.c
[header]: https://github.com/bringhurst/quorumkit/blob/master/api/c/include/quorumkit/raft/peer.h
