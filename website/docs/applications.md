---
sidebar_label: Applications
description: Build a shop that can retry orders, hand work to another printer and track a slow sale.
---

# Applications

Ada paid. The printer jammed. Should the cashier take her order again?

Start with [two tills](./java/two-tills.md). Give Raft and Paxos the
same rule for a sale, then [lose the reply](./java/lost-receipt.md) on
each log. The rest of the job belongs to the application.

## Orders and receipts

Give each order a number. [Store the result with the change](./recipes/versioned-value.md)
so the shop can [find Ada's receipt](./java/retry.md) after Bo pays.
Which number does the cashier use when Ada asks for a copy?

## Coordination

[Check two versions together](./java/cover.md) before sending the cover
to print. What if the old printer wakes up after a replacement takes
over? [Give the printer a way to refuse old work](./recipes/fenced-work.md),
then [try the handoff](./java/printer.md).

## Checkout

[Connect the sign, till and printer](./java/checkout.md). Give them
one second between them. [Time the order](./java/telemetry.md) and
find out how much of that second the printer got.

Use the [Java setup](./java/first-order.md#open-for-business) for the
programs. For the guarantees behind each call, see the [protocol guides](./guides.md).
