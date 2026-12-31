---
sidebar_label: Two edits at key 4
description: Follow two receipts through a split and a merge. Then race two edits to the map.
---

# Can the group at 4 grant both requests?

Alice pays for a copy at key 14. Bob pays at key 1. Their receipts
say **log 7, offset 0** and **log 7, offset 1**. Close the log and
split `[12,4)` at zero. Open logs 8 and 9, each with a
[link to log 7](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Sharding/Lineage.lean).

Each child records one more fee. Both new receipts say **offset 0**.
When the districts merge, which fee goes first?

Follow the key on the receipt. Alice's path has `(7,2)` then `(8,1)`.
Bob's has `(7,2)` then `(9,1)`. Each pair names a log and its final
record count. Neither child comes first. [Put log 8 before log 9](https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/Lineage.lean)
and Bob inherits a fee his district never recorded.

A merge needs adjacent halves with the same split
ID and parent image. Keep log IDs and operation IDs unique in the service.

[The proof](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Sharding/History/Lineage.lean)
follows a position through the branch. [Check the inherited
path](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/HistoryChecks/AppendResults.lean)
against the committed source at activation. A missing link leaves that
check open. Read the original log to check the bytes.

## Where does Bob resume after a merge?

Try a separate change at the National Goose Registry. Alice corrects
file 1042 in log 7. Close that log at two records and split the district
at file 1044. The west and east offices open logs 8 and 9. Each records
one visit. Merge the districts and print file 1042 from log 10.

Bob saved `(7, 1)` as the next unread position for file 1042. Which
visit does he read?

| Log | Offsets to read | What Bob sees |
| --- | --- | --- |
| 7 | `[1, 2)` | Alice's correction |
| 8 | `[0, 1)` | The west office visit |
| 10 | `[0, 1)` | The print record |

Run `lake build HistoryTests.Resume` from the checkout root. In [the
example][resume-run], file 1046 takes the east branch through log 9.
A cursor at `(7, 2)` can skip the archive. At `(7, 3)` the cursor is
past the seal and the [read plan][resume] fails.

[Checkpoint.unread][resume-proof] checks that the plan covers every
unread position once. Give each log a fresh ID. Use one committed map,
a barrier on the active log and verified pages for every slice. A short
read stops Bob before he can skip to the child.

Retry Alice's request 42. The owner checks the saved results on that
file's path, oldest first. The original bytes recover `(7, 1)` even
after a merge. New bytes conflict. A missing result table leaves the
outcome unknown. The owner needs an answer from every ancestor before
it can assign a new position.

[resume-run]: https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/Resume.lean
[resume]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Sharding/Resume.lean
[resume-proof]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Sharding/History/Resume.lean

## Now split a metadata shard

Use a separate ring for the metadata that locates logs. Group 7 asks
to split `[12,4)` into two shards. Its neighbors ask to merge `[4,6)`
and `[6,8)`. [Reserve the rows](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Sharding/Transfer.lean)
and their neighbors in one directory entry. Both changes need group 8
at key 4. The winner holds its groups through activation. Each group
keeps its own voters throughout.

```sh
lake build QuorumKit.Sharding.History QuorumKit.AtomicCommit.History
lake env lean --run lean/examples/sharding/Transfer.lean
```

```text
0 41 1 0 false 12:4:7:1- 4:6:8:1+ 6:8:9:1+ 8:12:10:1+
1 41 1 5 true 0:4:12:2- 4:6:8:1+ 6:8:9:1+ 8:12:10:1+ 12:0:11:2-
1 41 1 5 true 0:4:12:2+ 4:6:8:1+ 6:8:9:1+ 8:12:10:1+ 12:0:11:2+
```

Read each line as map version, operation, jobs, prepares and commit.
Each row gives start, end, group and generation. `+` admits requests
in the current term. `-` pauses the range.

1. Save the intent. Abort is still possible. Freeze at the old groups
   and save their retirement before reporting success. **Finish forward
   from the freeze.** Seal the tails. On restart copy the whole image,
   including the saved request results, and compare it with the sealed source.
2. Prepare groups 7, 8, 10, 11 and 12 for operation 41. Recover the
   [decision](decision.md) from the journal. Install the map and its
   publication marker together. The new owners still wait.
3. Activate the successors. A delayed abort or activation changes nothing.
   Dropping an assignment requires the current revision. A physical
   delete also needs [proof of the remaining copies](exchange.md).

[Try the race](https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/storage/test_transfer.py)
with `uv run --locked pytest tests/simulation/storage/test_transfer.py`.
[uv](https://docs.astral.sh/uv/getting-started/installation/) installs pytest. Start with
empty journals, map version 0 and all four grants. Deliver the other
request at any cut, restart once, try one late abort and repeat the
activation. Check every key after each step. The search visits 202
states and 485 transitions through depth 16 with two terminals and no
cutoffs. Serving on intent creates two writers at key 12 on `split`.
[Try two independent edits](https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/Transfer.lean)
in both orders too.

[The proof](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Sharding/History/Transfer.lean)
uses a durable directory and an authenticated transaction decision.
The host must enforce each local stop, bind the image and votes to the
operation and read the current map before activation. Progress needs a
live quorum for each participant, intact source data, room for the new
copies and eventual delivery under stable leaders. A timeout grants no
permission to serve.

[Lose the coordinator](decision.md) between the last prepare and the
decision. Can the districts finish the move?
