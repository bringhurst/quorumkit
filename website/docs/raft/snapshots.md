---
slug: /explanation/snapshots
sidebar_label: Snapshots
---

# The follower that knew too much

Rewind to Ada's order in term 8. This time we let B's reply out of
[the drawer](./commit.md) right away, so A knows Steve committed at
index 7. A has also heard that C made it through 6.

C catches up, learns that 7 committed, and applies Steve. It takes a
snapshot: a picture of the shop at 7, plus the term and voters at that
point. Now C can discard the log through 7.

I'll lose C's reply and unplug B. A and C have **identical application
state**. Watch them try to agree.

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

Try deleting first. One power cut and C has neither the orders nor a
picture of what they bought. Publish a verified image durably **first**.
Now a crash may leave us with both. [SnapshotRecovery][snapshot-recovery]
shows that reopen chooses the same suffix even partway through removing
the old log.

The shop's name for the Moon is only half of what we must recover.
Who gets to vote? [SnapshotVoters][snapshot-voters] starts with the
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
