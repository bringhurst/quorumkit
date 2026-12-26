---
sidebar_label: C
description: Run the Raft voting rule in C. Restart a voter with its saved term and vote, then ask it to vote again.
---

# C: Does a vote survive a restart?

Two cashiers want to lead the Moon shop. A asks B for a vote in term 8.
B says yes and restarts. C asks for B's vote in the same term. All three
have the same log. What will B tell C? What if C tries again in term 9?

The [C API][header] lets you run one Raft decision at a time. Here
`saved` plays the part of B's disk. A is candidate 1 and C is candidate 3.

```c
#include <stdio.h>

#include "quorumkit/raft.h"

int main(void) {
  const quorumkit_raft_log_position tip = {.term = 7, .index = 6};
  const quorumkit_raft_hard_state initial = {.term = 8};
  quorumkit_raft_replica* b = quorumkit_raft_replica_create(initial, tip);

  if (b == NULL) {
    return 1;
  }

  quorumkit_raft_vote_request request = {.term = 8, .candidate = 1, .last_log = tip};
  const quorumkit_raft_vote_result first = quorumkit_raft_request_vote(b, request);
  const quorumkit_raft_hard_state saved = first.hard_state;
  printf("A in term 8: %s\n", first.granted ? "yes" : "no");
  quorumkit_raft_replica_destroy(b);

  b = quorumkit_raft_replica_create(saved, tip);
  if (b == NULL) {
    return 1;
  }

  request.candidate = 3;
  const quorumkit_raft_vote_result second = quorumkit_raft_request_vote(b, request);
  printf("C in term 8: %s\n", second.granted ? "yes" : "no");

  request.term = 9;
  const quorumkit_raft_vote_result third = quorumkit_raft_request_vote(b, request);
  printf("C in term 9: %s\n", third.granted ? "yes" : "no");

  quorumkit_raft_replica_destroy(b);
  return 0;
}
```

## Run the vote

Install [the native build tools](../how-to/build-and-test.md). From the
root of the checkout on Linux or macOS, build the SDK and [vote.c][vote]:

```sh
cmake -S . -B build -DBUILD_TESTING=OFF -DCMAKE_INSTALL_LIBDIR=lib
cmake --build build --parallel 4
cmake --install build --prefix "$PWD/build/sdk"

cmake -S api/c/examples/raft -B build/vote -DCMAKE_PREFIX_PATH="$PWD/build/sdk"
cmake --build build/vote
./build/vote/vote
```

```text
A in term 8: yes
C in term 8: no
C in term 9: yes
```

`quorumkit_raft_request_vote` returns the answer and the term and vote
B must remember. Restarting from `saved` leaves B's vote with A for all
of term 8. In term 9 B has a fresh vote.

Change `saved` to `initial` in the second call to `quorumkit_raft_replica_create`.
Rebuild and run again. Now both candidates get B's vote in term 8.
[Run the same requests in Lean](../raft/first-vote.md) to see the rule
behind each answer.

## Use the rule in your own program

Link your C11 target to the installed SDK:

```cmake
find_package(QuorumKit CONFIG REQUIRED)
target_link_libraries(my_app PRIVATE QuorumKit::RaftC)
```

Keep each replica on the thread that created it. Authenticate requests
and check the group and sender before handing them to the replica.
Save any change to the term or vote on stable storage before replying,
even on a refusal. Stop on a write error. Recover from the latest
complete state and log. Destroy the handle when you're done.

To see an entire election, [crash the leader in a C simulation](../how-to/build-and-test.md#install-the-library).
To drive your own network, follow the [Raft transitions](../reference/transitions.md).

[header]: https://github.com/bringhurst/quorumkit/blob/master/api/c/include/quorumkit/raft.h
[vote]: https://github.com/bringhurst/quorumkit/blob/master/api/c/examples/raft/vote.c
