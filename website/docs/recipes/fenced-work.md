---
sidebar_label: Fence a worker
description: Give the printer a fencing token so it can refuse a job from a previous operator.
---

# The printer that remembered the future

The National Goose Registry orders 10,000 copies of its annual report.
Alice sends the job to the press and her laptop freezes. By the time
it wakes up, Bob has taken over and sent the same job.

You run the press. Two jobs have arrived, each signed by a registrar
who held the lock. Which one can you refuse?

## Give the printer one integer

Keep the name of the operator in a [versioned value](./versioned-value.md).
Each assignment gets a new revision. That revision is the **fencing
token**. It counts changes of operator. The editors can change the
cover as often as they like without giving anyone the keys to the press.

1. Change the operator conditionally and give the new revision to the
   printer. The printer accepts a positive number at least as large as
   the one it has saved. It remembers the largest number across restarts.
2. Wait for the printer to confirm the save before the new operator
   starts work. A vacant post needs a new revision too, so the last
   operator loses access even if nobody takes over.
3. Send the token with every job. The printer checks that the token
   equals the saved number and accepts the job in **one transaction**.

Suppose the printer has 7 on file for Alice. Bob gets 8. Cover the
right column and decide which requests you would accept.

| Request at the printer | Answer |
| --- | --- |
| Bob installs 8. | Save 8. |
| Alice sends a job with 7. | Refuse. |
| Alice's laptop tries to install 7 again. | Refuse. |
| Bob sends a job with 8. | Accept. |

One report, 10,000 copies. Now move Alice's job up one row.

When it arrives, the printer still has 7 on file. Both jobs go through.
The Registry needs paper for 20,000 copies. If you also need to recognize
a repeated job, give it a [stable request number](../java/checkout.md).

The host must authorize both the assignment and the installation. Anyone
can guess what comes after 8. The device must also be able to check the
token and accept the write atomically.

See the [single-threaded C++ example](https://github.com/bringhurst/quorumkit/blob/master/api/cpp/examples/recipes/revision.hpp),
[the handoff in `revision_simulation`](./versioned-value.md#example)
and the [Lean proof](https://github.com/bringhurst/quorumkit/blob/master/lean/examples/recipes/Revision.lean)
that a fence never goes backwards. Curator's [lock recipe](https://curator.apache.org/docs/recipes-shared-reentrant-lock/)
describes the lost connection. [Wake Alice's laptop in Java](../java/printer.md)
to see which number it can still send.
