---
slug: /applications
sidebar_label: Combining protocols
description: Run one state machine on Raft and Paxos. Read a name from ABD and save it with the request.
---

# Combining protocols

Alice wants a certified copy of the inspection notice. The board says
Steve when she opens her ticket. By the time her dollar reaches the fee
book, the board says Shirley. Which name should the printer use?

Use [ABD](../abd/index.md) for the notice and [Raft](../raft/index.md)
or [Paxos](../paxos/index.md) for the fee book. Each protocol answers
one part of the question. The ticket ties the answers together.

<span id="orders-and-receipts" />

## Requests and receipts

Start with [one state machine on two logs](../java/two-tills.md).
Give both tills the same rule for a fee. Then [lose a correction receipt](../java/lost-receipt.md)
on each log and see what the next desk recovers.

Give each request a number. [Save the receipt with the charge](../java/retry.md)
so a retry can return Alice's original receipt after Bob pays.
[Check a receipt after the fee book moves](../storage/receipts.md).
Who can record the next fee?

## Checkout

[Connect the board, till and printer](../java/checkout.md). Put the name
Alice saw on her ticket. Send that same ticket to the till on every try.
The printer recognizes a repeat by the group, applicant and request number.

[Drop a ping to the printer](../java/missed-probes.md). See how the host
uses SWIM reports to schedule packets and counts the votes that come back.
Then [cut power to C](../java/power-cut.md). Which group gets the last
spare disk?

Give the whole checkout one second. [Measure each step](../java/telemetry.md)
to find out how much time the printer got. The examples use the
[Java setup](../java/correction.md#getting-started).

## Coordination

What if two workers both think they own the printer? Follow the
[Raft coordination examples](../raft/index.md#coordination) to see
how the printer can tell whose jobs to accept. Then [give two printers
the same address](../java/printer-directory.md). Which one did A miss?

[Start D on C's old port](../java/reuse-port.md) with C's reply still
in A's inbox. Who can answer the next ping? Who can vote for A?
