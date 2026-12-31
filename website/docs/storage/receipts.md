---
sidebar_label: Retry after a move
description: Follow two replies to request 2 across a district boundary.
---

# Did Bob pay twice?

Bob has two replies to request 2. Both say **log 4, offset 1**.
The accounts office wants to know how many times to charge him.

Start with an empty fee book. Alice requests a copy for *Steve*.
Bob asks for *Shirley* in the same district, key 14. The west office
records both fees. Bob hears nothing. By the time he tries again,
the east office has taken over.

Count the charges, saved results and replies before you run the check.

Start at the checkout root with Python 3.11 or newer. Bob needs only
the recording and the reader. Copy both to an empty directory.

```sh
work=$(mktemp -d)
cp tests/simulation/storage/history.py tests/simulation/storage/retry.case "$work/"
(cd "$work" && python3 history.py retry.case)
rm -r "$work"
```

```text
2 charges, 2 saved results, 3 replies
```

<span id="follow-the-order-number" />

## Follow the request number

The request number is an [idempotency key](terms.md). Bob uses the same
number on each retry. The offset tells him where to read the result.

[Split the ring at zero](./ring.md) to see which group gets key 14.
The [trace](https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/storage/retry.case)
starts with `fees1 16`, an empty book with 16 keys. Each line starts
with a virtual tick. Read lines at the same tick in file order.

| Event | Fields in order | Who records it? |
| --- | --- | --- |
| `request` | request number, key, bytes in hex | The caller, on each try |
| `own` | key, group, generation | The service, when the writer starts |
| `retire` | key, group, generation | The service, when the writer stops for good |
| `record` | request number, key, bytes in hex, group, generation, lineage, offset | The book, once per durable charge |
| `issue` | request number, lineage, offset | The book, when it saves the result |
| `reply` | request number, lineage, offset | The caller, on each delivery |

West saves Bob's request at offset 1 in history 4. East finds the same
request number and bytes. Both replies name `(4, 1)`. A new owner can
start another history. It must keep the old positions readable.
The [retry contract](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Specification/Storage.lean)
checks each reply against a saved charge. `SavedResults.same_request` proves
that two replies for the same request agree.

Try removing `6 retire 14 west 1` from a copy of the trace. The
[observer](https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/storage/history.py)
reports `two owners` when east starts. Restore that line and repeat
`5 issue 2 4 1`. The observer reports `result saved twice`.

Run both cases from the checkout root with
[uv](https://docs.astral.sh/uv/getting-started/installation/):

```sh
uv run --locked pytest tests/simulation/storage/test_history.py
```

## What can go wrong?

The observer needs a complete trace of charges and changes of authority.
A cached route tells Bob where to send a request. Only a current writer
may save it. During a move the key can have no writer. Neither a timeout
nor a clock reading gives another group permission to write.

Assume honest peers, authenticated messages and a deterministic application.
Packets can arrive late, out of order, twice or never. A crash loses
memory. Reopen the same identity from its last successful save. After
a failed save, stop until recovery finds a complete state or repairs
the partial write. Give an empty replacement disk a new identity.

Three metadata voters can lose one and still elect a leader. An active
segment needs all three data copies to acknowledge a charge. After a
failure, sealing needs at least one intact copy with proof of the
prefix and a fence against old writes. Losing every intact copy loses
the data. Stop and report the loss. To resume, the group needs stable
leaders, live quorums, enough disk space and eventual delivery between
the groups and copies doing the work. Safety needs no deadline or lease.

This example checks an event log. The observer relies on the host to
report each durable change. It cannot check a disk flush from a reply.
[Compare the recordings](recordings.md) to see what the operator learns from a second
recording. [Find the proof](evidence.md) for each claim.
