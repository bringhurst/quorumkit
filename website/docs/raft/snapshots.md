---
slug: /explanation/snapshots
sidebar_label: Snapshots
---

# The follower that knew too much

The ferry office has just sent the Registry a postcard confirming that
file 1042 now says Steve. Throw the postcard away.

Here's what the leader at the north office (A) knows. The front desk
(B) confirmed Alice's correction in term 8, so A committed it at index
7. The last reply from the ferry (C) covered index 6.

On board the ferry, the computer has caught up, learned that 7 committed
and applied Steve. It takes a **snapshot** of the files at 7, along with
the term and voter list at that point. Now it can discard the log through 7.

Unplug the front desk. A and C have identical files. Watch them try to
agree.

```text
A: Let's start after index 6.
C: I only go back to 7.
A: OK. I'll back up. My last confirmed match is 6. Let's start after 6.
```

How many times can we have this conversation? All night.

Usually a rejection means the leader guessed too far ahead. Here it
guessed too far **back**. Give C a way to say so: include the snapshot's
index and term in the rejection. A checks the pair against its own log
and probes *after* 7. A successful append can now confirm a match or a
fresh read. The hint alone proves neither. [Try losing that reply in
the simulator](/compat/braft/simulation).

## Can we keep entry 8?

Now reverse the problem. A has compacted through 7 and C is still
behind. C needs the image itself. Suppose it arrives with index 7,
term 8, ahead of C's known commit. C may already have an entry at 8
from an earlier leader. Does that entry belong after Steve?

| Local entry 7 | Decision |
| --- | --- |
| Term 8 | Same prefix. Keep entries after 7. |
| Another term | Discard the incompatible log. |
| Past the local tip | The image becomes the tip. |
| Inside the log, term unreadable | Stop before publication. We don't know which row to use. |

[Snapshot.lean][snapshot] makes the keep/discard decision. The driver
catches the last case before asking Lean. [SnapshotPrefix][snapshot-prefix]
uses log matching to explain why replay from a matching image works.

## Now crash between publication and deletion

Try deleting first. A power cut can leave the ferry without either the
log or a copy of the files. Publish a verified image durably **first**.
Now a crash may leave us with both. [SnapshotRecovery][snapshot-recovery]
shows that reopen chooses the same suffix even partway through removing
the old log.

The file says Steve again. Who gets to vote? [SnapshotVoters][snapshot-voters] starts with the
image's voters and reads the surviving suffix. A stale configuration
in discarded bytes gets no vote.

[ChangingSnapshots][changing-snapshots] does a neat trick. Expand the
image back into committed entries and imagine one enormous append from
index zero. `reopen_snapshot_matches_append` gets the same logical log
and commit position. Nobody sends that monster over the wire.

`reopen_recaptured_image` starts from one image and applies only the
intervening entries to build the next. State and voters agree with full
replay. Verifying bytes and [loading the image](../reference/storage.md#snapshots)
are still the host's job.

So a snapshot remembers who could vote at the cut. What if we
[replace every one of those voters](./changing-voters.md)?

[snapshot]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/Snapshot.lean
[snapshot-prefix]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Snapshot/SnapshotPrefix.lean
[snapshot-recovery]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Snapshot/SnapshotRecovery.lean
[snapshot-voters]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Snapshot/SnapshotVoters.lean
[changing-snapshots]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Snapshot/ChangingSnapshots.lean
