---
slug: /bpcon
sidebar_label: BPCon
description: Run a BPCon drawing in Lean. Lose the receipt and find out why the shop needs the voter who never voted.
---

# Why ask C? C never voted.

Ada wants to call the Moon *Steve*. Bo wants *Shirley*. The shop holds
one drawing. A, B and D vote for Steve. B takes the only copy of the
receipt home.

The next cashier opens the three notebooks left on the counter.

| Voter | Approved | Voted for |
| --- | --- | --- |
| A | Steve | Steve |
| C | Steve | Nobody |
| D | Shirley | Steve |

One of the four voters can lie. The cashier wants to run the drawing
again. Which names can go back in the hat? Cover C's approval with
your thumb. Does your answer change?

## Try it in Lean

From the [checkout root](../how-to/build-and-test.md), run:

```sh
lake build QuorumKit.BPCon.Acceptor
lake env lean --run examples/bpcon/Witness.lean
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

Suppose the cashier tells A, B and C to approve Steve and tells D to
approve Shirley. It's the first ballot. Nobody has voted yet. Both
customers entered the drawing. Either name can win.

Each honest voter can **approve** one name in this ballot. Three
matching approvals tell the voters which name to **vote** for. D sees the
approvals from A, B and C. That's how D gets Shirley in one column
and Steve in the other. C goes to lunch before casting a vote.

Could the cashier also get three approvals for Shirley? Try B, C and D.
B and C would both have to approve twice. At least one will refuse.
[Try it with three voters and two signatures](../protocols/faults.md).
How many voters would have to lie then?

Three matching votes settle the drawing. Ada can take those signed
votes home and check them herself. The trouble today is that B has them.

## What can the next cashier do?

Give the first ballot number 1. Ask A, C and D to promise to sit out
ballot 1 from now on. Each sends back the page above. To clear Steve
for ballot 2, the cashier cites ballot 1. Check two things:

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

This is **BPCon**, the Byzantine Paxos protocol in Lamport's
[*Byzantizing Paxos by Refinement*][paper], §§4–6. A faulty voter can
sign two stories, pass on old messages or say nothing. Fix the voters
and their keys before the drawing. With `3f + 1` voters, at most `f`
can be faulty throughout. Count `2f + 1` distinct voters for a receipt.
The approval check above needs `f + 1` witnesses.

| Question | Try this |
| --- | --- |
| Why can the cashier clear both names at first? | [Spend one instruction in PCon](../protocols/pcon.md). |
| Can a later ballot pick a different winner? | [Trace both receipts through the proof](../protocols/bpcon.md#what-does-the-proof-erase). |
| How can Ada check a copy at home? | [Check the signatures in C](../protocols/bpcon.md#check-a-receipt-offline) or [ask two cashiers in Java](../java/verify.md). |
| When can a voter sign? | [Cut the power inside a C++ save](../protocols/bpcon.md#what-if-the-power-fails-inside-save). |
| Can two receipts pass and still disagree? | [Give A an old disk](../protocols/bpcon.md#what-if-a-forgets-a-promise). |

The Lean example starts with the three disks and assumes each page
came from its owner. [Follow both ballots][ballots] with
`lake build HistoryTests.BPCon` to check how those disks got there.
The native examples check Ed25519 signatures with OpenSSL 3. Give each
honest voter one writer and its latest disk. Keep it offline if that
disk might be stale.

The argument for one winner needs no clock. Getting a receipt takes
more. An honest cashier needs a turn long enough to collect the pages,
get the approvals and deliver the votes before a higher ballot gets in
the way. A receipt answers one question about one drawing. For the
list of orders and the dollars in the till, follow [the shop's log](../paxos/shop.md).

[example]: https://github.com/bringhurst/quorumkit/blob/master/examples/bpcon/Witness.lean
[ballots]: https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/BPCon.lean
[paper]: https://lamport.azurewebsites.net/pubs/web-byzpaxos.pdf
