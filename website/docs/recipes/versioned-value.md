---
sidebar_label: Retry a versioned write
description: Save the result of a conditional update so a retry can recover it after a change of leader.
---

# Did Alice put Steve on the cover?

The National Goose Registry keeps the name for the cover of its annual
report in a single field. Alice asks the editor to put Steve there if
the field is still at revision 6. Her reply goes missing. When she
calls back, the editor [reads the field](../reference/reads.md) and
finds Shirley.

Did Alice's change go through?

Here are the requests in log order. Each registrar numbers requests
from 1. Try filling in the last receipt before you look at it.

| Client and request | Expected revision | New name | Receipt | Name now |
| --- | ---: | --- | --- | --- |
| Alice 1 | 6 | Steve | Changed, 7, Steve | Steve |
| Bob 1 | 7 | Shirley | Changed, 8, Shirley | Shirley |
| Alice 1 | 6 | Steve | Changed, 7, Steve | Shirley |

Both names on the last line are right. Bob could only have replaced
Steve because Alice's change went through. If the new leader compared
6 with 8 on the retry, it would tell her the change failed.

## Command and result

How much history does the editor need to keep? Suppose Alice waits for
each reply before sending another command. As soon as request 2 arrives,
we know she got the receipt for request 1. One slot per client will do.

Give each client a stable ID and allow one unanswered command per client.
A log entry holds the ID, sequence number, expected revision and new
value. As each replica applies the entries in order, it checks the
client's slot:

- An exact repeat of the last command gets the saved receipt.
- An old number, a gap or a repeat with different fields leaves the
  state alone and gets no result.
- For the next number, change the value and increment the revision if
  the revision matches and the counter has room. Save the command,
  success flag, revision and value even if the comparison failed.

Reply after local apply. Alice can now send the same command after a
timeout or a change of leader. To survive a restart of her own laptop,
she needs to save the command before sending it.

## Recovery

Try restoring a snapshot that says Shirley and leaves out Alice's receipt.
We're back to the question at the top of the page. A checkpoint needs
the value, revision and every client's last command and receipt together.
Clearing the value counts as an update too.

The table grows with the client count. Decide when an ID can safely
leave the table before deleting receipts. Reusing an ID can bring an
old command back to life.

## Example

Try the same rule on the field that names the press operator. Alice
gets revision 1 and loses her reply. Can she recover it after the
election? When Bob takes over at revision 2, can the old leader catch
up from a snapshot that still names Alice?

Run `./test.sh` from the [checkout root](../how-to/build-and-test.md).
In the results, look for `revision_simulation`. It checks both answers
on three replicas. See the [C++ cell](https://github.com/bringhurst/quorumkit/blob/master/api/cpp/examples/recipes/revision.hpp),
[Lean retry proofs](https://github.com/bringhurst/quorumkit/blob/master/lean/examples/recipes/Revision.lean)
and Curator's [Distributed Atomic Long](https://curator.apache.org/docs/recipes-distributed-atomic-long/).

Now put Steve back on the cover. Can Alice use the [portrait she drew
the first time](../java/cover.md)?
