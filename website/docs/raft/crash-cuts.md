---
slug: /explanation/crash-cuts
sidebar_label: Interrupted writes
---

# How much of a failed append succeeded?

The Registry is replacing the last three entries on the ferry's disk.
You have the plug in your hand. How much of an edit can survive if you
pull it **before** the ferry sends a reply?

Suppose the follower has five entries and knows the first two are
committed. Call them `a` through `e`. A new leader agrees through `b`
and sends `x y` to replace the rest. Imagine the store removes old
records from the end, one at a time. Where would you cut the power?

```text
[a b c d e]   original log
[a b c d]     crash while cutting
[a b c]       crash while cutting, a little later
[a b]         finished cutting
[a b x]       crash while appending
[a b x y]     crash one instruction before replying
```

“Append failed” is a surprisingly large family of logs. In the last
row every byte of the new log made it to disk.

## What survives every cut?

Run your finger down the first two columns. Every row keeps `a b`.
Now look at the rest. Each row is a prefix of the old log or the
planned new log. There's no row with a stray `e` after `x`. That's what
we're asking the storage implementation to guarantee.

Notice what the follower can afford to forget. It may have to relearn
its commit index after a restart. It still has the committed commands.

[AppendFailure.lean][append-failure] includes the term/vote write before
the log edit. Even a rejected append can leave a higher term on disk.
A failed call sends **no** success. A fully surviving write can be modeled
as acceptance, a dropped reply, and a crash.

What if I cut the power again during repair? [AppendStorage.lean][append-storage]
allows any number of cuts. Pick the part of the log you need to check:

- A surviving record. `StorageReached.log_matching` traces it to its
  original proposal.
- An earlier reply. `StorageReached.counted_match_is_durable` can still
  find the successful write behind it.
- A new leader. `StorageReached.leader_completeness` carries the prefix
  through the next election with fixed voters.

## Can we make the problem smaller?

We drew `a b` six times and never touched either entry. Imagine that
prefix is a million entries long. Do we need to hand all of it to Lean
just to plan the cut?

[AppendWindow][append-window] omits a known prefix through the earlier
of the commit and previous indexes, respecting the snapshot base. Pass
the correct boundary term. Add the omitted length to the keep count and
you get the full edit back.

We can also move the write to [another thread](../reference/storage.md#move-an-append-to-a-worker).
[DeferredAppend][deferred-append] gives the job one ticket. Prepare
releases no reply. A matching completion takes the normal step, an
interrupted step, or a crash before any writes. `quorumkit_raft_prepare_append`
keeps the next Lean state separate until completion.

An old ticket can't finish a new job. An old worker can still write to
a file. Join it before reopening the store. You can [cut a real segment
in the simulator](/compat/braft/simulation#cut-power-during-repair) to
see what the next worker finds.

We've saved the trouble of reading `a b` to plan every edit. Could we
[throw those entries away](./snapshots.md) and keep just their effect?
[Stop during replay](./last-update.md) to see which entries still need
the application after a snapshot.

[append-failure]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Model/AppendFailure.lean
[append-storage]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Persistence/AppendStorage.lean
[append-window]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Replication/AppendWindow.lean
[deferred-append]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Replication/DeferredAppend.lean
