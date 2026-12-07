# QuorumKit

QuorumKit runs Raft rules checked in Lean behind C and C++ interfaces. Its
braft adapter reads and writes braft replica directories and talks to braft
voters over brpc. Northguard's test suite exercises both engines. The broker
still uses braft.

The [documentation](website/docs/index.md) covers builds, simulation,
architecture, and braft compatibility.

## Build and test

Install [Elan](https://github.com/leanprover/elan), CMake 3.24 or newer,
and a native C and C++20 toolchain. Elan reads `lean-toolchain` to select
the Lean version. From the repository root:

```sh
./test.sh
```

The script builds the Lean library, rechecks the compiled declarations with
`leanchecker`, audits their axioms, and runs the C and C++ smoke tests.
The audit allows `propext`, `Classical.choice`, and `Quot.sound`. Run
`lake build` to check the proofs and build the library alone. Build outputs
are under `.lake/build/`.

## What runs in Lean

[`Vote.lean`](lean/QuorumKit/Vote.lean) implements the follower side of
`RequestVote`. It checks the request term, the follower's current vote, and
whether the candidate's log is at least as up to date. Lean checks proofs that
a step never lowers the term, that granting a vote records the candidate, and
that a recorded vote cannot change within its term.

[`Append.lean`](lean/QuorumKit/Append.lean) checks the previous log term and
merges entries from a leader in the current term. It keeps entries through the
commit index and never lowers that index. The Lean build checks both properties.
[`Edit.lean`](lean/QuorumKit/Edit.lean) proves that applying the returned log
edit gives the same result as merging the two logs. Payloads stay in the host.
[`Window.lean`](lean/QuorumKit/Window.lean) proves that starting from a known
prefix term yields the same edit and commit index. The follower can skip the
committed prefix when checking a heartbeat.
[`Follower.lean`](lean/QuorumKit/Follower.lean) handles the term on append.
Lean checks that the term never falls and a vote stays recorded in its term.

[`Quorum.lean`](lean/QuorumKit/Quorum.lean) checks majorities for stable and
joint voter lists. A joint quorum shares a voter with every old quorum and
every new quorum. Lean checks both claims.

[`Election.lean`](lean/QuorumKit/Election.lean) starts a campaign with a self
vote and counts replies for that campaign. Its election proof assumes the
counted grants match votes recorded in the term. [`Replica.lean`](lean/QuorumKit/Replica.lean)
tracks the role. It requires a quorum to enter the leader role and steps down
on an append in the current term or later. Lean checks that an active vote
reply cannot lower the term. Pre-vote replies from an old round leave state
unchanged. A pre-vote grant without a quorum leaves the hard state unchanged
when the remote term is not higher.

[`Commit.lean`](lean/QuorumKit/Commit.lean) advances the leader's commit index
through a current-term entry matched by a quorum. Lean proves that the index
never falls and that each advance meets the term and quorum checks.

[`Membership.lean`](lean/QuorumKit/Membership.lean) plans joint and stable
configuration entries. Lean proves that the previous configuration entry must
commit first and that adjacent configurations have intersecting quorums.
The leader uses the planned configuration to check commit for each
configuration record. It waits for all earlier log entries to commit before
changing the quorum.

## What the host does

[`quorumkit.h`](cpp/include/quorumkit.h) is the C ABI. Create an opaque replica
from its hard state and last log position. Creation initializes Lean for the
process and attaches the calling thread. Create, use, and destroy each replica
on the same worker. Keep the library loaded until workers exit. Call
`quorumkit_request_vote()`. It returns a decision and the next hard state. A
host must persist a changed term or vote before sending a reply. A denied vote
can still advance the term.

`quorumkit_append_entries()` takes the local log terms, the local commit
index, and the leader's request. The host writes the returned hard state
and log edit before replying. It stops and reopens the replica on a write
error. The host carries forward the resulting commit index and applies
committed entries in order.

`quorumkit_begin_pre_campaign()` starts a pre-vote round under the current
configuration. A quorum starts an election. Use `quorumkit_begin_campaign()`
when the host already checked the pre-votes. The host syncs the new term and
self vote before sending vote requests or acting as leader.
`quorumkit_receive_vote_reply()` takes the term of the request and the term of
the reply. The host syncs any term change before sending more requests.
`quorumkit_append_local()` assigns a log position in the leader's term.
`quorumkit_leader_commit()` checks commit using the active configuration
and the durable matches reported by the host. `quorumkit_append_membership()`
changes the quorum for the next log position. The host syncs that record
before using the new quorum.

The [C++ API](cpp/include/quorumkit/replica.hpp) owns the C handle. The
[native tests](tests/) cover recovered votes, joint elections, append retries,
term changes on rejection, and log edits after a snapshot boundary.

## braft compatibility

The compatibility code builds with CMake and a protobuf installation that
includes `protoc`. Run `cmake -S . -B build` and `cmake --build build` from
the repository root. Run `ctest --test-dir build -L simulation` for the
standalone deterministic driver tests.

The [hard state codec](compat/braft/include/quorumkit/braft/hard_state.hpp)
reads and writes the term and vote file under `data/raft_meta`. It uses the
braft protobuf fields and the four-byte big-endian length prefix. The writer
syncs the file, renames it over the old file, and syncs the directory.

The [log record codec](compat/braft/include/quorumkit/braft/log_record.hpp)
reads and writes entries from braft segment files. It checks the header and
payload with MurmurHash3 or CRC32C. It reports short records separately from
checksum errors. The [log metadata codec](compat/braft/include/quorumkit/braft/log_metadata.hpp)
reads and syncs `log_meta`, which records the first live log index.
[`SegmentLog`](compat/braft/include/quorumkit/braft/segment_log.hpp) recovers
closed and open segments and indexes their entries. It truncates a short
record at the end of the open segment. It fails on checksum errors and gaps.
It also appends and replaces suffixes, rotates segment files, and advances
`log_meta` before removing segments covered by a snapshot. Keep braft stopped
while QuorumKit owns the directory. The storage test gives rewritten segments
back to braft and reads their contents.

The [snapshot manifest codec](compat/braft/include/quorumkit/braft/snapshot_manifest.hpp)
reads `__raft_snapshot_meta` from the latest published snapshot directory. It
preserves the snapshot position, joint configuration, and per-file metadata.
The host writes and loads application files. QuorumKit syncs and publishes the
snapshot directory before compacting the log.

Configure Northguard with `-DQUORUMKIT_SOURCE_DIR=/path/to/quorumkit` and
build `test_quorumkit_hard_state`, `test_quorumkit_log_record`,
`test_quorumkit_append_entries`, `test_quorumkit_follower`,
`test_quorumkit_snapshot`, `test_quorumkit_rpc`, and `test_quorumkit_driver`.
Run `ctest -L quorumkit`
in that build directory.
The storage tests reopen term, vote, log, and snapshot metadata with braft.
A single-voter test stops braft, replays its log with QuorumKit, writes a new
entry, and restarts braft on the same files. Each engine holds the directory
alone. The test checks that both writes survive and the term advances.
They also read and write records using both segment checksums.

[`FollowerReceiver`](compat/braft/include/quorumkit/braft/follower_receiver.hpp)
reads braft pre-vote, `RequestVote`, and `AppendEntries` bodies. It runs the Lean rules
and syncs changed term, vote, and log state before replying. A storage failure
stops replies until the receiver is reopened from disk. The host passes peer
IDs as they appear on the wire and the position and voters from its snapshot.
The receiver recovers the latest voter lists from the log. The host reads newly
committed entries by index and applies them in order. It can also start a
campaign, build braft pre-vote and vote requests, and pass replies back to
Lean. The receiver writes the self vote before returning the campaign status.

The leader path syncs local entries before making them available for
replication. It sends one append per voter at a time and retries from an
earlier index when the follower rejects the previous log position. It counts
only replies for the outstanding call. Lean checks commit against the active
configuration. Northguard tests commit and apply binary payloads in both
leader directions over loopback with a running braft node.

`ChangeVoters()` starts a membership change after the log has caught up to
commit. Send appends to every peer returned by `ReplicationPeers()`. The
leader catches up added peers, writes a joint record, and writes a final
record once the joint record commits. It pauses new data proposals until the
change commits. `CancelVoterCatchup()` can stop a change before the joint
record is written. A leader that is removed steps down once the final record
commits. The tests recover a joint record across restart and finish the
change. A loopback test replaces a QuorumKit leader with a stock braft voter
and restarts braft using its new configuration.

The Northguard tests use braft protobuf types and reopen the files with braft.
They exercise suffix replacement, recovery of joint and final configurations,
and errors before the vote and append replies. One test starts from a braft
snapshot manifest and log suffix, writes through QuorumKit, then reopens the
log with braft.

The [append codec](compat/braft/include/quorumkit/braft/append_entries.hpp)
encodes and decodes `AppendEntries` protobuf bodies and the data attachment.
The Northguard test checks binary payloads, a joint configuration, and the
optional reply fields against braft. It also sends a decoded conflict to the
Lean core and checks the log edit.

The [RPC adapter](compat/braft/include/quorumkit/braft/rpc.hpp) registers
`braft.RaftService` and `braft.FileService` with brpc and sends calls over
`baidu_std`. It uses its own protobuf descriptor pool so both engines can
link in one process. Dispatch hands the request to the host's replica queue.
Northguard tests use braft stubs over loopback to vote and append against a
durable QuorumKit follower. They also check snapshot request fields and file
attachments over the wire. The [snapshot file reader](compat/braft/include/quorumkit/braft/snapshot_files.hpp)
serves a published snapshot by reader ID. The braft copier test fetches its
manifest and a file in several chunks. The [snapshot downloader](compat/braft/include/quorumkit/braft/snapshot_download.hpp)
fetches the manifest and files into a staging directory, checks the requested
log position and voters, and syncs the files before publishing. Tests fetch
from a stock braft reader and reopen the result with braft.

Use `-DQUORUMKIT_BUILD_BRPC=ON` to find a standalone brpc installation through
`pkg-config`. The adapter also builds when the parent provides `brpc::brpc`.

[`Driver`](compat/braft/include/quorumkit/braft/driver.hpp) schedules elections,
heartbeats, and replication retries on one thread. Feed it monotonic time and
RPC events. Send the drained requests and pass back each token on completion
or timeout. `NextDeadline()` tells the host when to call `Tick()`. Route incoming
`InstallSnapshot` calls to `BeginSnapshotInstall()`. Download on a worker, then
call `CompleteSnapshotInstall()` on the replica thread. Installation checks the
term again, publishes the snapshot, and loads it before replying. Pass that
published snapshot on reopen. Recovery can finish the log rebase if the replica
stopped after publication. Use `SaveSnapshot()` to capture the state at the last
applied index and compact through it. Set `start_snapshot_reader` so the leader
can offer its published snapshot to a peer that needs compacted entries. Keep
the reader in the request token until completion or timeout. The host manages
snapshot cleanup and must keep a directory while a reader uses it. The driver
checks the expected term on proposals and applies commits in order. A leader
steps down when current replies no longer reach a quorum. This check does not
grant a read lease. `TransferLeadership()` pauses proposals and configuration
changes while a voter catches up and starts an election. A transfer that
leaves the old leader in the same term expires after one election timeout.
The mixed braft test transfers leadership in both directions with braft's
leader lease disabled. The driver stops on apply errors. Northguard driver
tests use a virtual clock and a network queue to test failover, log repair,
membership changes, leadership transfer, and replay.

[`LiveRuntime` and `LiveReplica`](compat/braft/include/quorumkit/braft/live_replica.hpp)
run the driver over brpc. Replicas share the listener and worker threads.
Each replica owns its directory lock and keeps its driver on one worker.
Snapshot downloads use separate workers. The host sets the network policy.
The worker recovers Raft storage, calls `prepare`, loads the application
snapshot, and registers the RPC route in that order. Pass the
advertised peer ID in braft's `host:port:index` form. Stop and join the
replica before opening its files with a different engine. Stock braft does
not take the QuorumKit directory lock.

The proofs cover the Lean rules. Broker integration remains open.
