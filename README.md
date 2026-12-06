# QuorumKit bootstrap

QuorumKit builds a native Lean library and calls it from C and C++. It is a
standalone prototype. The broker build and its Raft backend are unchanged.

## Build and test

Install [Elan](https://github.com/leanprover/elan) and a native C and C++20
toolchain. Elan reads `lean-toolchain` to select the Lean version. From the
repository root:

```sh
./quorumkit/test.sh
```

The script runs `lake build`, links two programs against the Lean library, and
runs both. To build the Lean library alone, run `lake build` in `quorumkit/`.
Build outputs are under `quorumkit/.lake/build/`.

## What runs in Lean

[`Vote.lean`](lean/QuorumKit/Vote.lean) implements the follower side of
`RequestVote`. It checks the request term, the follower's current vote, and
whether the candidate's log is at least as up to date. Lean checks proofs that
a step never lowers the term, that granting a vote records the candidate, and
that a recorded vote cannot change within its term.

## What the host does

[`quorumkit.h`](cpp/include/quorumkit.h) is the C ABI. Call
`quorumkit_initialize()` at startup and use the API on that thread. Create an
opaque replica from its hard state and last log position, then call
`quorumkit_request_vote()`. It returns a decision and the next hard state. A
host must persist a changed term or vote before sending a reply. A denied vote
can still advance the term.

The [C test](tests/vote_smoke.c) exercises the vote rules.
The [C++ API](cpp/include/quorumkit/replica.hpp) owns the C handle. The
[C++ test](tests/vote_smoke.cpp) starts a replica from a recovered vote.

The proofs cover the Lean transition only. The prototype has no election
driver, replication, quorum tracking, storage, or network I/O.
