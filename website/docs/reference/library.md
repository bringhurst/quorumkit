# Library reference

Link the CMake target `quorumkit_native` to use the C ABI or the C++ wrapper.
Include `quorumkit.h` in C or `quorumkit/replica.hpp` in C++.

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

Keep the handle on one thread. The host stores log payloads and writes each
term, vote, or log edit before using it to acknowledge a request.
