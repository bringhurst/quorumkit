# Library reference

Link `QuorumKit::QuorumKit` in CMake for the C++ storage and recovery API.
It uses C++ types in its public headers.

## Low-level interfaces

Link `QuorumKit::Core` and include `quorumkit/replica.hpp` to call the
core transitions from C++. Language bindings can link `QuorumKit::C` and
include [`quorumkit.h`](https://github.com/bringhurst/quorumkit/blob/master/c/include/quorumkit.h).

| Interface | Use |
| --- | --- |
| `Replica::Create` | Recover the term, vote, and last log position. |
| `GetStatus` | Read the term, vote, role, and last log position. |
| `BeginPreCampaign`, `BeginCampaign` | Start an election round using the active voters. |
| `PreVote`, `RequestVote` | Check a candidate's term and log position. |
| `AppendEntries` | Check the matching prefix and return the log edit and commit index. |
| `AppendLocal`, `LeaderCommit` | Advance the leader's log and commit entries using durable matches. |
| `AppendMembership`, `MembershipCommitted` | Enter joint consensus and finish a voter change. |
| `InstallSnapshot` | Check the snapshot position and decide whether to keep the log suffix. |

## Storage and recovery

Use `RecoverLog` with a `Storage` implementation and a snapshot position.
Recovery returns the durable term, the peer name in the vote, and the log
suffix. The replica uses its peer table to map that name to a local ID.
Recovery verifies a published snapshot before it discards a conflicting
suffix or advances a log that ends before the snapshot.

Restore the application through the snapshot or a durable application
checkpoint before receiving traffic. Write the checkpoint's applied index
with the application state so restart can tell which entries to replay.
The durable log can contain uncommitted entries. Replay only as Raft
establishes commit.

For a live install, call `CommitSnapshotInstall()` after `InstallSnapshot`
accepts the position. Pass a callback to sync and publish the snapshot and
a callback to load it into the application. The library compacts the log
between those calls. On an error, stop using the replica and recover it
from disk.

Keep the handle on one thread. The host stores log payloads and writes each
term, vote, or log edit before using it to acknowledge a request.
