---
slug: /applications
sidebar_label: Combining protocols
description: Run one state machine on Raft and Paxos. Read a name from ABD and save it with the order.
---

# Combining protocols

Use [ABD](../abd/index.md) for the name on the sign and [Raft](../raft/index.md)
or [Paxos](../paxos/index.md) for the log of sales. The sign can change
between the read and the sale. Which name did Ada buy?

## Orders and receipts

Start with [one state machine on two logs](../java/two-tills.md).
Give both tills the same rule for a sale. [Lose Ada's reply](../java/lost-receipt.md)
on each log and see what the next cashier recovers.

Give each order a number. [Save the receipt with the sale](../java/retry.md)
so a retry can return Ada's original receipt after Bo pays.
[Check a receipt after the order book moves](../storage/receipts.md).
Who can accept the next sale?

## Checkout

[Connect the sign, till and printer](../java/checkout.md). Put the name
Ada saw on her ticket. Send that same ticket to the till on every try.
The printer recognizes a repeat by the group, customer and order number.

[Drop a ping to the printer](../java/missed-probes.md). See how the shop
uses SWIM reports to schedule packets and counts the votes that come back.
Then [cut power to C](../java/power-cut.md). Which group gets the last
spare disk?

Give the whole checkout one second. [Measure each step](../java/telemetry.md)
to find out how much time the printer got. The examples use the
[Java setup](../java/first-order.md#open-for-business).

## Coordination

What if two workers both think they own the printer? Follow the
[Raft coordination examples](../raft/index.md#coordination) to see
how the printer can tell whose jobs to accept. Then [give two printers
the same address](../java/printer-directory.md). Which one did A miss?

[Start D on C's old port](../java/reuse-port.md) with C's reply still
in A's inbox. Who can answer the next ping? Who can vote for A?
