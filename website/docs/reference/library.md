# Library reference

Link `QuorumKit::QuorumKit` in CMake and include `quorumkit/replica.hpp` to
use the C++ library. For C, link `quorumkit_native` and include `quorumkit.h`.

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

Use `RecoverReplica` with a `Storage` implementation to open a replica from
its term, vote, log, and snapshot position. Recovery verifies a published
snapshot before discarding a conflicting suffix or advancing a log that
ends before the snapshot.

For a live install, call `CommitSnapshotInstall()` after `InstallSnapshot`
accepts the position. Pass a callback to sync and publish the snapshot and
a callback to load it into the application. The library compacts the log
between those calls. On an error, stop using the replica and recover it
from disk.

Keep the handle on one thread. The host stores log payloads and writes each
term, vote, or log edit before using it to acknowledge a request.
