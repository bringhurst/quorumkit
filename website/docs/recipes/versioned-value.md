---
sidebar_label: Retry a versioned write
---

# Did I just rename the Moon twice?

Ada paid for Steve. Bo paid for Shirley. A [read](../reference/reads.md)
settles what the almanac should print today. Now Ada is back at the
counter asking whether we took her dollar.

Here's what happened. Ada sent “change the Moon's name to Steve,
provided it's still revision 6.” The leader committed her order and a
shark ate the cable carrying her reply. By the time she tried again,
Bo had already bought Shirley. What should the new leader tell her?

```text
request             result                  Moon now
Ada #1, 6 → Steve   changed, 7, Steve        Steve
Bo  #1, 7 → Shirley changed, 8, Shirley      Shirley
Ada #1, 6 → Steve   changed, 7, Steve        Shirley
```

Look at that last line. Both names are right. Ada needs the **receipt**
from revision 7. If we ran her comparison against revision 8, we'd tell
her the order failed. Good luck explaining the charge on her card.

## Command and result

How many receipts do we need to keep? If Ada waits for an answer before
sending order 2, the arrival of order 2 tells us she's got receipt 1.
That buys us a wonderfully small filing cabinet: one slot per client.

Give each client a stable ID and a sequence starting at 1. Allow one
unanswered command per client. Put the ID, sequence, expected revision,
and new value in one log entry. As each replica applies entries in
committed order, it checks the client's slot:

- Exact repeat of the client's last command? Return its saved receipt.
- Same number with different fields, an old number, or a gap? Change
  nothing. Return no result.
- Next number? If the expected revision matches and the counter has room,
  change the value and increment the revision. Record the command, success
  flag, revision, and value **even if the comparison failed**.

Reply after local apply. Now Ada can resend the identical command after
a timeout or leader change. If her laptop can restart too, have it save
the command before sending.

## Recovery

Imagine restoring Shirley from a snapshot that forgot Ada's receipt.
We're back to arguing about her dollar. Checkpoint the value, revision,
and all last commands and receipts together. Even clearing the value is
an update, so keep counting.

The table grows with the client count. Plan ID retirement before deleting
receipts. Reusing an ID can resurrect an old command.

## Example

`revision_simulation` tries this on three replicas, including a lost reply,
a new leader, and snapshot restore. See the [C++ cell](https://github.com/bringhurst/quorumkit/blob/master/api/cpp/examples/recipes/revision.hpp),
[Lean retry proofs](https://github.com/bringhurst/quorumkit/blob/master/lean/examples/recipes/Revision.lean),
and the inspiration, Curator's [Distributed Atomic Long](https://curator.apache.org/docs/recipes-distributed-atomic-long/).

The shop can now spot a stale request. Can we teach the
[almanac printer](./fenced-work.md) the same trick?
