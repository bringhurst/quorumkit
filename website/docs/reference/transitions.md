---
sidebar_label: C ABI and C++ transitions
---

# Bring your own driver

The Registry can run its file service and printer queue with the
standard driver. Suppose you're writing a simulator. You'd like to ask B “Would you vote
for A?” a million times, each time moving the crash a little closer to
the disk write. It would be nice to decide exactly when the disk gets
involved.

That's where the driver itself starts. It asks the Raft core what a
request would change, then arranges the writes and replies. You can
ask the same questions from your own event loop.

For C++, link `QuorumKit::RaftCore` and include `quorumkit/raft/replica.hpp`.
For a language binding, link `QuorumKit::RaftC` and start with
[`quorumkit/raft.h`](https://github.com/bringhurst/quorumkit/blob/master/api/c/include/quorumkit/raft.h).
`quorumkit::raft::Replica` owns the `quorumkit_raft_replica` handle. Keep its entire lifetime on one thread.

For example, start B with the term and vote you recovered. Give it A's
request and inspect the result before deciding which writes your
simulated disk will remember. Here are the calls for that election and
the log traffic that follows it.

| Question | C++ transition |
| --- | --- |
| Where did I leave off? | `Replica::Create` takes the recovered term, vote, and last log position. `GetStatus` also reports the role. |
| Can I win? | `BeginPreCampaign`, `BeginCampaign` use the active voters. |
| Would I vote for you? | `PreVote`, `RequestVote` check term and log position. |
| Which entries change? | `AppendEntries` checks the prefix and returns the edit and commit index. |
| How far can I commit? | `AppendLocal` grows the leader log. `LeaderCommit` counts durable matches. |
| Have I heard from enough voters? | `HasLeaderQuorum` checks contacts without changing state. Include yourself if you count. |
| Who votes next? | `AppendMembership`, `MembershipCommitted` enter and finish a joint change. |
| Could a proposed group lose B? | [Try another failure](../raft/changing-voters.md#can-we-afford-another-failure) with `ConfigurationView::CanLose`. No replica needed. |
| Can I keep the tail? | `InstallSnapshot` checks the cut and decides whether the suffix survives. |

Once you own the writes, you also own the rule that kept B from voting
twice: **sync the term, vote, and log edit before replying**. Whether
you do that bookkeeping yourself or use the [driver](./library.md),
there's a satisfying way to check the order. [Pull the plug](../explanation/testing-architecture.md).
