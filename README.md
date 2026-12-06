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

[`Append.lean`](lean/QuorumKit/Append.lean) checks the previous log term and
merges entries from a leader in the current term. It keeps entries through the
commit index and never lowers that index. The Lean build checks both properties.

[`Quorum.lean`](lean/QuorumKit/Quorum.lean) checks majorities for stable and
joint voter lists. A joint quorum shares a voter with every old quorum and
every new quorum. Lean checks both claims. The host API currently calls the
vote transition.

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

## braft compatibility

The compatibility code builds with CMake and a protobuf installation that
includes `protoc`. Run `cmake -S . -B build` and `cmake --build build` in
`quorumkit/`.

The [hard state codec](compat/braft/include/quorumkit/braft/hard_state.hpp)
reads and writes the term and vote file under `data/raft_meta`. It uses the
braft protobuf fields and the four-byte big-endian length prefix. The writer
syncs the file, renames it over the old file, and syncs the directory.

Configure Northguard with `-DQUORUMKIT_SOURCE_DIR=/path/to/quorumkit` and
build `test_quorumkit_hard_state`. Run `ctest -L quorumkit` in that build
directory. The round-trip test writes metadata with Northguard's braft,
updates it through QuorumKit, and reopens it with braft.

[`VoteReceiver`](compat/braft/include/quorumkit/braft/vote_receiver.hpp)
reads braft `RequestVote` protobuf bodies for a fixed voter list. It passes
the request to Lean and syncs changed metadata before returning a reply body.
The host passes the peer IDs as they appear on the wire. A storage failure
stops replies until the receiver is reopened from disk. The Northguard test
uses the braft protobuf types for both directions and checks the failure path.

The proofs cover the Lean rules. The prototype has no election driver,
replication driver, runtime membership changes, or network transport.
