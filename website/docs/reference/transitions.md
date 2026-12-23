---
sidebar_label: C ABI and C++ transitions
---

# Bring your own driver

Suppose you want to ask Raft “Would you vote for me?” a million times
without writing to a disk. Perfectly reasonable. You're either writing a
simulator or running for office.

For C++, link `QuorumKit::Core` and include `quorumkit/replica.hpp`.
For a language binding, link `QuorumKit::C` and start with
[`quorumkit.h`](https://github.com/bringhurst/quorumkit/blob/master/c/include/quorumkit.h).
`Replica` owns the C handle. Keep its entire lifetime on one thread.

| Question | C++ transition |
| --- | --- |
| Where did I leave off? | `Replica::Create` takes the recovered term, vote, and last log position. `GetStatus` also reports the role. |
| Can I win? | `BeginPreCampaign`, `BeginCampaign` use the active voters. |
| Would I vote for you? | `PreVote`, `RequestVote` check term and log position. |
| Which entries change? | `AppendEntries` checks the prefix and returns the edit and commit index. |
| How far can I commit? | `AppendLocal` grows the leader log. `LeaderCommit` counts durable matches. |
| Have I heard from enough voters? | `HasLeaderQuorum` checks contacts without changing state. Include yourself if you count. |
| Who votes next? | `AppendMembership`, `MembershipCommitted` enter and finish a joint change. |
| Can I keep the tail? | `InstallSnapshot` checks the cut and decides whether the suffix survives. |

On a real network **sync the term, vote, and log edit before replying**.
The [driver](./library.md) does that bookkeeping if you'd rather skip the election campaign.
