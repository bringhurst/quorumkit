---
sidebar_label: Interrupted writes
---

# How much of a failed append succeeded?

A follower needs to change `[a b c d e]` to `[a b x y]`.
Imagine the store removes old records from the end, one at a time.

```text
[a b c d e]   original log
[a b c d]     crash while cutting
[a b c]       crash while cutting, a little later
[a b]         finished cutting
[a b x]       crash while appending
[a b x y]     crash one instruction before replying
```

“Append failed” is a surprisingly large family of logs.

## What survives every cut?

In this example the follower already knew `a b` committed. Every row
keeps `a b`. Every row is a prefix of the old log or the planned new
log. The follower can forget its commit index on restart and still have
all the committed commands.

[AppendFailure.lean][append-failure] includes the term/vote write before
the log edit. Even a rejected append can leave a higher term on disk.
A failed call sends **no** success. A fully surviving write can be modeled
as acceptance, a dropped reply, and a crash.

[AppendStorage.lean][append-storage] lets this happen repeatedly.
`StorageReached.log_matching` traces surviving records to their original
proposals. `StorageReached.counted_match_is_durable` can still find a
successful write behind an earlier reply. `StorageReached.leader_completeness`
carries the prefix through the next election with fixed voters.

## Can we make the problem smaller?

Yes. [AppendWindow][append-window] omits a known prefix through the earlier
of the commit and previous indexes, respecting the snapshot base. Pass
the correct boundary term. Add the omitted length to the keep count and
you get the full edit back.

We can also move the write to [another thread](../reference/storage.md#move-an-append-to-a-worker).
[DeferredAppend][deferred-append] gives the job one ticket. Prepare
releases no reply. A matching completion takes the normal step, an
interrupted step, or a crash before any writes. `quorumkit_prepare_append`
keeps the next Lean state separate until completion.

An old ticket can't finish a new job. An old worker can still write to
a file. Join it before reopening the store.

[Cut a real segment in the simulator.](/compat/braft/simulation#cut-power-during-repair)

[append-failure]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Model/AppendFailure.lean
[append-storage]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Runtime/AppendStorage.lean
[append-window]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Runtime/AppendWindow.lean
[deferred-append]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Runtime/DeferredAppend.lean
