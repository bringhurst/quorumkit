---
slug: /bpcon
sidebar_label: BPCon
description: Use BPCon to choose one value when some voters may lie. Check the signed votes on a receipt.
---

# BPCon

BPCon is a form of Paxos that tolerates Byzantine faults. A faulty
voter can lie, sign conflicting messages or stay silent. Use BPCon
when someone needs to check a decision offline. They can take the
signed votes home.

Take four voters and allow one to lie. In each ballot, an honest voter
needs matching approvals from three voters before it can vote for a
value. Three matching votes from distinct voters make a receipt.

## Why ask C? C never voted.

The National Goose Registry needs one caption for the cover of its
annual report. Alice submits *Steve*. Bob submits *Shirley*.

Mallory runs desk B. She signs an approval for Steve and another for
Shirley in the same ballot. Both signatures check out.

A, B and D vote for Steve. Mallory takes the only receipt home. The
clerk on the morning shift finds three notebooks on the counter.

| Voter | Approved | Voted for |
| --- | --- | --- |
| A | Steve | Steve |
| C | Steve | Nobody |
| D | Shirley | Steve |

The printer needs a receipt. Which caption can the clerk put to a
second vote? Cover C's approval with your thumb. Does your answer change?

## Try it in Lean

From the [checkout root](../how-to/build-and-test.md), run:

```sh
lake build QuorumKit.BPCon.Acceptor
lake env lean --run lean/examples/bpcon/Witness.lean
```

```text
Steve: true
Shirley: false
Steve after C forgets: false
```

Open [the drawing][example]. The first two answers use all three
notebooks. For the last one we erase C's approval. We still have both
votes for Steve. What did we lose?

## Why two columns?

Suppose the coordinator tells A, B and C to approve Steve and tells D to
approve Shirley. It's the first ballot. Nobody has voted yet. Alice and Bob
both entered the drawing. Either name can win.

Each honest voter can **approve** one name in this ballot. Three
matching approvals tell the voters which name to **vote** for. D sees the
approvals from A, B and C. That's how D gets Shirley in one column
and Steve in the other. C goes to lunch before casting a vote.

Can Mallory get three approvals for Shirley too? Try B, C and D.
B has already signed twice. C would have to do the same.
[Try it with three voters and two signatures](../protocols/faults.md).
How many voters would have to lie then?

Three matching votes settle the drawing. Alice can take those signed
votes home and check them herself. The trouble today is that B has them.

<span id="what-can-the-next-cashier-do" />

## What can the morning clerk do?

Give the first ballot number 1. Ask A, C and D to promise to sit out
ballot 1 from now on. Each sends back the page above. To clear Steve
for ballot 2, the coordinator cites ballot 1. Check two things:

1. **Read the vote column.** We need three reports. Each must show
   a vote for Steve in ballot 1 or no vote at all. A and D say Steve.
   C has no vote. Shirley fails this check.
2. **Read the approval column.** Who remembers getting permission to
   approve Steve? A and C. With two witnesses, at least one saw a real
   permission. A alone could have made it up.

That's the last line of output. Erasing C's approval costs us the
second witness. Keep the page intact and A, C and D can approve Steve,
vote for Steve and print another receipt. What happens if B brings the
first one back tomorrow?

## Follow the receipt

For the general rule, see Lamport's [*Byzantizing Paxos by Refinement*][paper],
§§4–6. Fix the voters and their keys before the drawing. With `3f + 1`
voters, at most `f` can be faulty throughout. Count `2f + 1` distinct
voters for a receipt. The approval check during recovery needs `f + 1`
witnesses.

| Question | Try this |
| --- | --- |
| Why can the coordinator clear both names at first? | [Spend one instruction in PCon](../protocols/pcon.md). |
| Can a later ballot pick a different winner? | [Trace both receipts through the proof](../protocols/bpcon.md#what-does-the-proof-erase). |
| How can Alice check a copy at home? | [Check the signatures in C](./receipt.md#check-a-receipt-offline) or [ask two desks in Java](../java/verify.md). |
| When can a voter sign? | [Cut the power inside a C++ save](./receipt.md#what-if-the-power-fails-inside-save). |
| Can two receipts pass and still disagree? | [Give A an old disk](./replay.md). |

The Lean example starts with the three disks and assumes each page
came from its owner. [Follow both ballots][ballots] with
`lake build HistoryTests.BPCon` to check how those disks got there.
The native examples use OpenSSL 3.5 or later to check Ed25519 and
ML-DSA-65 signatures on each page. Give each honest voter one writer
and its latest disk. Keep it offline if that disk might be stale.

The argument for one winner needs no clock. Getting a receipt takes
more. An honest coordinator needs a turn long enough to collect the pages,
get the approvals and deliver the votes before a higher ballot gets in
the way. A receipt answers one question about one drawing. To record a fee for
each copy, follow [the fee book](../paxos/takeover.md).

[example]: https://github.com/bringhurst/quorumkit/blob/master/lean/examples/bpcon/Witness.lean
[ballots]: https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/BPCon.lean
[paper]: https://lamport.azurewebsites.net/pubs/web-byzpaxos.pdf
