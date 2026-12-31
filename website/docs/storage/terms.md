---
sidebar_label: Terms and units
description: Follow a record from replica acknowledgment to a consumer checkpoint.
---

# What does offset 42 mean?

A [receipt](receipts.md) for **log 7, offset 42** identifies one record.
Two successful reads at that position must return the same bytes. A
consumer that finishes the record can save **43** as its next offset.
Where do those numbers come from?

## Who can write?

A **partition** holds part of the data. A **key range** describes which
keys belong there. A **replica** holds a copy. A **replica group** can
serve several ranges. The [partition map](ring.md) assigns each range to
a group. A split or merge changes the map.

An **assignment epoch** counts changes of owner. The [routing model](routes.md)
calls it `generation`. A **Raft term** counts election rounds within one
group. A **fencing token** lets a recipient reject work from a former
owner. The recipient must check it at the point where the write takes
effect. A packet can wait in a queue through an entire election.

## What survived the crash?

A **segment** stores consecutive records from a log. A [seal](seal.md)
fixes its final length. A **segment roll** starts the next segment. A
segment starting at offset 40 with three records covers `[40,43)`.
Its last record has segment index 2 and log offset 42.

A **cumulative acknowledgment** (ACK) covers a prefix. The writer records
how many records each replica has saved in the segment. An ACK of 3
covers all three. The writer waits for every assigned replica. Other
[replication policies](election.md) can require a different set. State the policy and
which storage operation must finish before an ACK can leave.

The **high watermark** here is the first offset past the committed prefix.
With all three records committed it is 43. A **read barrier** lets a
reader establish how far the log had committed during its call. The
replica serving the read must have the data through that point.

The **log start offset** is the first position still available under the
retention policy. Removing a prefix advances that offset. The surviving
records keep their positions. The [lineage](transfer.md) of a key tells a
reader which logs to follow through a split or merge.

## How does a retry find the same record?

A **producer** appends a record. A **consumer** reads it. An
**idempotency key** identifies one request across retries. In this book
the request number is unique across all callers. The writer saves the
payload and position together so a [retry](stream.md) can recover the
result after a lost reply. A
sequence number scoped to one stream can repeat on the next connection.

Record the replica ACK, the commit, the saved result and delivery of the
reply separately. The producer can lose the reply after all the other
steps succeed. A **consumer checkpoint** records where to resume. Here it
holds the next offset to read for each partition.

See [the seal example](seal.md) to crash one replica before a write reaches
disk. [Checks by claim](evidence.md) lists the assumptions behind each
proof and the cases checked by replay.
