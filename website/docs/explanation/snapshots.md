---
sidebar_label: Snapshots
---

# The follower that knew too much

A, B, and C have the opening no-op at index 1. A commits Steve at 2
with B's help. C catches up, applies 2, and takes a snapshot. Lose C's
reply. Unplug B.

A and C have **identical application state**. Watch them try to agree.

```text
A: Let's start after index 1.
C: I only go back to 2.
A: OK. I'll back up. My last confirmed match is 1. Let's start after 1.
```

How many times can we have this conversation? All night.

Give C a better reply: the snapshot's index and term. A checks the pair
against its own log and probes *after* 2. A successful append can now confirm a
match or a fresh read. The hint alone proves neither.
[Run this exact failure](/compat/braft/simulation).

## Can we keep entry 8?

Now give a follower an image through index 7, term 3, ahead of its known
commit. It already has some log entries. What happens to the tail?

| Local entry 7 | Decision |
| --- | --- |
| Term 3 | Same prefix. Keep entries after 7. |
| Another term | Discard the incompatible log. |
| Past the local tip | The image becomes the tip. |
| Inside the log, term unreadable | Stop before publication. We don't know which row to use. |

[Snapshot.lean][snapshot] makes the keep/discard decision. The driver
catches the last case before asking Lean. [SnapshotPrefix][snapshot-prefix]
uses log matching to explain why replay from a matching image works.

## Now crash between publication and deletion

Publish a verified image durably **first**. [SnapshotRecovery][snapshot-recovery]
shows that reopen chooses the same suffix even partway through removing
the old log. [SnapshotVoters][snapshot-voters] starts with the image's
voters and reads the surviving suffix. A stale configuration in discarded
bytes gets no vote.

[ChangingSnapshots][changing-snapshots] does a neat trick. Expand the
image back into committed entries and imagine one enormous append from
index zero. `reopen_snapshot_matches_append` gets the same logical log
and commit position. Nobody sends that monster over the wire.

`reopen_recaptured_image` starts from one image and applies only the
intervening entries to build the next. State and voters agree with full
replay. Verifying bytes and [loading the image](../reference/storage.md#snapshots)
are still the host's job.

[snapshot]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Snapshot.lean
[snapshot-prefix]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Runtime/SnapshotPrefix.lean
[snapshot-recovery]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Runtime/SnapshotRecovery.lean
[snapshot-voters]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Runtime/SnapshotVoters.lean
[changing-snapshots]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Runtime/ChangingSnapshots.lean
