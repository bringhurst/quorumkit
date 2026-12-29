---
sidebar_label: Two edits at key 4
description: Follow a sale through two children and race neighboring metadata edits.
---

# Can the group at 4 grant both requests?

Start with application keys. Ada buys a name at 14 and Bo buys one
at 1. Close log 7 after those two sales. Split `[12,4)` at zero and
open logs 8 and 9. Both children [link to the same parent](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Sharding/Lineage.lean).
Give each child one more sale at its own offset zero. Merge the two
children. Which sale came first?

The shop never needed an order between those two sales. Follow the
branch for the key on the receipt. Ada's path has `(7,2)` then `(8,1)`.
Bo's has `(7,2)` then `(9,1)`. Each pair names a log and its final count.
[Concatenating both branches](https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/Lineage.lean)
changes Bo's history. A merge needs adjacent halves with the same split
ID and parent image. Keep log IDs and operation IDs unique in the service.

[The proof](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Sharding/History/Lineage.lean)
follows a position through the branch. Independently, [check the inherited
path](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/HistoryChecks/AppendReceipts.lean)
against the committed source at activation. A missing link leaves that
check open. Read the original log to check the bytes.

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
   including the order results, and compare it with the sealed source.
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
