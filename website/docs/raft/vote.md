---
sidebar_label: 'C: Recover a vote'
description: Run the Raft voting rule in C. Restart a voter with its saved term and vote, then ask it to vote again.
---

# C: Does a vote survive a restart?

The front desk votes for the north office and loses power. When the
lights come back on, the ferry office wants a vote too. It's still
term 8. What should the front desk say? What if the ferry tries again
in term 9?

Use the [C API][header] to play the front desk (B). All three logs
end at entry 6 from term 7. Nobody has filed Dave's correction yet.
The north office (A) is candidate 1 and the ferry office (C) is
candidate 3. `saved` plays the part of B's disk.

```c
// Can the ferry office get a second vote from the front desk in term 8?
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
  // This copy stands in for the disk write that must finish before a grant leaves.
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

Follow [the C setup](../api/c.md#getting-started) to build the SDK
and [vote.c][vote]. From the root of the checkout, run:

```sh
./build/registry-c/vote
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
Each can count its own vote too. That's two majorities of two.

[Run the requests in Lean](./first-vote.md). This time try the term 9
request again after B saves the correction at index 7. Can C still win?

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

To see an entire election, [start three C processes](../api/c.md#three-voters-in-separate-processes).
Follow the [Raft transitions](../reference/transitions.md) to see what each voter saves.

[header]: https://github.com/bringhurst/quorumkit/blob/master/api/c/include/quorumkit/raft.h
[vote]: https://github.com/bringhurst/quorumkit/blob/master/api/c/examples/raft/vote.c
