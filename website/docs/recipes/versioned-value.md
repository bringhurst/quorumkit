---
sidebar_label: Retry a write
---

# Did I just rename the Moon twice?

You send “change the Moon's name to Steve, provided it's still revision
6.” The leader commits it. A shark eats the cable carrying your reply.

Someone else names it Shirley.

You retry. What should the new leader say?

```text
request             result                  Moon now
Ada #1, 6 → Steve   changed, 7, Steve        Steve
Bo  #1, 7 → Shirley changed, 8, Shirley      Shirley
Ada #1, 6 → Steve   changed, 7, Steve        Shirley
```

Look at that last line. Both names are right. Ada asked for a **receipt**.
For today's name she needs a [read](../reference/reads.md).

## Command and result

Give each client a one-entry memory.

Use stable client IDs. Start each sequence at 1 and allow one unanswered
command per client. Put all four fields in one log entry. Apply in
committed order:

- Exact repeat of the client's last command? Return its saved receipt.
- Same number with different fields, an old number, or a gap? Change
  nothing. Return no result.
- Next number? If the expected revision matches and the counter has room,
  change the value and increment the revision. Record the command, success
  flag, revision, and value **even if the comparison failed**.

Reply after local apply. On timeout or leader change, resend the identical
command. Persist it before sending if the client can restart.

## Recovery

Checkpoint the value, revision, and all last commands and receipts together.
The table grows with the client count. Plan ID retirement before deleting
receipts. Reusing an ID can resurrect an old command. Clearing the value
is another update. Keep counting.

## Example

`revision_simulation` tries this on three replicas, including a lost reply,
a new leader, and snapshot restore. See the [C++ cell](https://github.com/bringhurst/quorumkit/blob/master/examples/recipes/revision.hpp),
[Lean retry proofs](https://github.com/bringhurst/quorumkit/blob/master/examples/recipes/Revision.lean),
and the inspiration, Curator's [Distributed Atomic Long](https://curator.apache.org/docs/recipes-distributed-atomic-long/).
