---
sidebar_label: Receipts after a move
description: Check who owns key 14 when Bo retries an order after a lost reply.
---

# Did Bo pay twice?

Ada buys the name *Steve* at key 14. Bo pays next and loses his
reply. The shop moves the book from west to east. Bo retries order 2.
Two copies of his reply arrive. How many sales should we find?

From the repository root, with Python 3.11 or newer:

```sh
cd tests/simulation/storage
python3 history.py retry.case
```

```text
2 sales, 2 receipts, 3 replies
```

## Follow the order number

The order number is an [idempotency key](terms.md). Bo uses the same
number on each retry. The offset tells him where to read the result.

[Split the ring at zero](./ring.md) to see which group gets key 14.
The [trace](https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/storage/retry.case)
starts with `shop1 16`, an empty shop with 16 keys. Each line starts
with a virtual tick. Read lines at the same tick in file order.

| Event | Fields in order | Who records it? |
| --- | --- | --- |
| `order` | order number, key, bytes in hex | The caller, on each try |
| `own` | key, group, generation | The service, when the writer starts |
| `retire` | key, group, generation | The service, when the writer stops for good |
| `record` | order number, key, bytes in hex, group, generation, lineage, offset | The book, once per durable sale |
| `issue` | order number, lineage, offset | The book, when it saves the receipt |
| `reply` | order number, lineage, offset | The caller, on each delivery |

West saves Bo's order at offset 1 in history 4. East finds the same
order number and bytes. Both replies name `(4, 1)`. A new owner can
start another history. It must keep the old positions readable.
The [receipt contract](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Specification/Storage.lean)
checks each reply against a saved sale. `ReceiptBook.same_order` proves
that two replies for the same order agree.

Try removing `6 retire 14 west 1` from a copy of the trace. The
[observer](https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/storage/history.py)
reports `two owners` when east starts. Restore that line and repeat
`5 issue 2 4 1`. The observer reports `duplicate receipt`. Run
`uv run --locked pytest test_history.py` here to check both failures.
[uv](https://docs.astral.sh/uv/getting-started/installation/) installs pytest.

## What can go wrong?

The observer needs a complete trace of sales and changes of authority.
A cached route tells Bo where to send a request. Only a current writer
may save it. During a move the key can have no writer. Neither a timeout
nor a clock reading gives another group permission to write.

Assume honest peers, authenticated messages and a deterministic shop.
Packets can arrive late, out of order, twice or never. A crash loses
memory. Reopen the same identity from its last successful save. After
a failed save, stop until recovery finds a complete state or repairs
the partial write. Give an empty replacement disk a new identity.

Three metadata voters can lose one and still elect a leader. An active
segment needs all three data copies to acknowledge a sale. After a
failure, sealing needs at least one intact copy with proof of the
prefix and a fence against old writes. Losing every intact copy loses
the data. Stop and report the loss. To resume, the shop needs stable
leaders, live quorums, enough disk space and eventual delivery between
the groups and copies doing the work. Safety needs no deadline or lease.

This example checks an event log. The observer relies on the host to
report each durable change. It cannot check a disk flush from a reply.
[Run the shop](shop.md) to see what the operator learns from a second
recording. [Find the proof](evidence.md) for each claim.
