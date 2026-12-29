---
sidebar_label: When C missed every send
description: Compare the reports at three peers when a partition heals.
---

# What if C missed the leave?

The ferry office reopens with a list of machines to repair. It says
node 9 is dead and node 10 is alive. Both entries are wrong. Node 9
has restarted at incarnation 8. Node 10 has left the Registry and
node 11 has taken its address.

The north office, A, told the front desk, B. The front desk tried
twice to reach the ferry, C. Both packets were lost. Restore the links.
Will C cross node 9 off the repair list?

Run [the same nine ticks](https://github.com/bringhurst/quorumkit/blob/master/lean/examples/swim/Exchange.lean)
twice. A sends to B, B to C and C to A. The second run adds an exchange
of full tables when B joins A, then every other tick between successive
pairs. Each side sends all its rows, including those that used both
tries. Links to C heal at tick 3. Replay C's old reports at tick 7.

```sh
lake build QuorumKit.SWIM.History
lake env lean --run lean/examples/swim/Exchange.lean
```

```text
gossip: still stale, 1757 bytes, 6 false repairs
exchange: 3 ticks, 2284 bytes, 3 false repairs
```

At tick 6 C exchanges tables with A. All three agree. Count a false
repair proposal each tick from tick 3 when C would replace the live
node 9. No proposal changes an assignment. The byte count includes
lost sends, [55 bytes per probe and 17 per row](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SWIM/Wire.lean).
Count just the rows for table exchange. Tick 7 replays old input from
disk. Add `--trace` to see each view. [The observer](https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/storage/test_exchange.py)
checks the rows and counts at every tick.

## Which report wins?

[The merge](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SWIM/Exchange.lean)
compares reports for one node by incarnation, then by state. At the
same incarnation, a leave beats any other report. A dead report beats
a suspicion, which beats an arrival. The [proof](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SWIM/History/Exchange.lean)
shows that grouping, order and duplicates preserve the result. Clocks
and send counts belong to each observer. See [SWIM](../swim/reports.md)
and [Shapiro et al.](https://inria.hal.science/inria-00555588/document), §2.3.

Keep every leave. A restart in this model needs the latest durable
incarnation and must save the next one before announcing itself.
A lost disk or a leave requires a new ID. Before dropping old rows the
service would have to make old observers reload a current table and
reject all earlier reports still in flight.

After changes stop, each winning row needs a live holder and fair
delivery between every pair. [Skipping spent rows](https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/Exchange.lean)
can leave C behind forever. Ask the owning service to resolve any
conflict over a route or permission to remove a copy.

## Does an old delete follow the address?

After `./test.sh`, use [uv](https://docs.astral.sh/uv/getting-started/installation/)
to run `uv run --locked pytest tests/simulation/storage/test_returning.py`.
[Give node 11 the address of node 10](https://github.com/bringhurst/quorumkit/blob/master/lean/examples/segmented-log/Returning.lean).
The [directory](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SegmentedLog/Inventory.lean)
knows the two sealed records. Repair the short copy, trim the extra
record on the long copy and publish the new one. Retire 10 only after
checking all three remaining disks at the current revision.

Delay the arrival, inventory and delete for 10. Duplicate the delete
once. Restart the observer once and exchange tables after restart.
The search visits 36 states and 84 transitions through depth 6 with
one terminal and no cutoffs. Checking the target by address alone
loses the new disk on the first `delete`. [The proof](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SegmentedLog/History/Inventory.lean)
checks the copy ID, revision, retirement and all the remaining copies.

[Slow down the copy](stream.md). How many bytes can still be on the
wire when the receiver asks for a smaller window?
