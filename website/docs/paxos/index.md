---
slug: /paxos
sidebar_label: Paxos
description: Run a drawing in Lean, lose the winning receipt and trace the vote that saves the sale.
---

# Who won the drawing?

The Moon shop has one telescope left. Ada and Bo each want it. Five
cashiers, A through E, agree to hold a drawing. Each keeps a notebook.

A draws Ada. A and B both write down her name. Then the power goes out
at A, taking the only copy of the receipt with it. C wants to run the
drawing again. This time Bo's name comes out of the hat.

Can C give Bo the telescope?

Let's try a rule. The cashier running a drawing must ask four cashiers
what they remember. Two votes settle the drawing. Everyone can count
their own notebook.

## Try it in Lean

From the [repository root][repo], run:

```sh
lake build QuorumKit.Paxos QuorumKit.Paxos.History
lake env lean lean/examples/paxos/Drawing.lean
```

```text
some { ballot := 2, value := "Ada" }
```

Open [the drawing][drawing]. C asked B, C, D and E. Only B remembers
Ada. Why does that one answer carry so much weight?

B can't tell C how many other cashiers voted for Ada. Maybe B was the
only one. Maybe Ada won. C has to pick a name that works in both cases.

Now change the prepare count from four to three. C could ask C, D and E
and miss both votes. The [quorum check][quorum] rejects that rule.
[Try a few other counts](../protocols/quorums.md#one-drawing).

## Which notebook do we trust?

Give each attempt a number, called a *ballot*. A cashier can use a
ballot for one name in the drawing. Nobody else may use that number.

1. **Prepare.** Ask for a promise to refuse smaller ballots. Each
   [acceptor] saves its promise before replying. The reply includes its
   most recent vote, if it has one.
2. **Accept.** The [proposer] collects enough promises for this ballot.
   It copies the name from the highest vote in those replies. If nobody
   voted, it can use the name it drew. Each acceptor checks its promise
   and saves its vote before replying.

What if B answers twice? Keep one reply from each authenticated sender.
[The proposer][proposer] checks the whole table in `Promise.validBatch`.
A second row from B fails the check even if the other rows give C a
quorum. Each vote must come from an earlier ballot. B can vote again
before C gets the reply. See `Reached.valid_batch` in [the step proof][steps]
for why B's original reply still passes.

A quorum of saved votes for the same proposal *chooses* the winner.
A [learner] can announce the result once it sees enough matching replies.
The power can fail between those two events. That's how Ada can win
without a receipt.

This is [Classic Paxos, §2][simple]. We used [Flexible Paxos, §3][flex]
to pick the two quorum sizes. For five cashiers, try three promises and
three votes. Which rule would you use if the cashier running the drawing
lost power every few minutes?

## Run a log

Give each sale a numbered slot. The shop can reuse one prepare across
many slots. Each slot needs its own votes. What should the printer do
if the answer for slot 2 arrives first?

- [C and C++: Lose a reply](./shop.md), then [cut the power](./power.md).
- [Java: Open two cashiers](../java/cashiers.md), [check the balance](../java/balance.md)
  and [save the till](../java/checkpoint.md).

## Change one rule

- <span id="what-if-a-and-d-share-a-power-cord" />[Flexible Paxos](./grid.md) can name the voters in each quorum.
  <span id="can-two-different-columns-choose-different-names" />[Let two columns vote](./grid.md#can-two-different-columns-choose-different-names),
  <span id="what-if-e-has-already-erased-the-vote" />[erase a vote](./grid.md#what-if-e-has-already-erased-the-vote)
  or <span id="can-we-check-the-masks-another-way" />[check the voting sets in C](./grid.md#can-we-check-the-masks-another-way).
- [Fast Paxos](./fast.md) lets two customers propose at once.
- [Ring Paxos](./ring.md) sends the name from voter to voter.

## Follow the proof

- <span id="what-if-somebody-reports-a-higher-vote" />[Can a later ballot pick Bo?](./agreement.md)
  <span id="who-proposed-steve-first" />[Find the first proposal](./agreement.md#who-proposed-steve-first)
  and <span id="what-if-c-forgets-a-vote" />[restart C with a missing vote](./agreement.md#what-if-c-forgets-a-vote).
  <span id="what-did-we-prove" />[Check the assumptions](./agreement.md#what-did-we-prove).
- <span id="keep-selling-names" />[Can we print slot 2 yet?](./log.md)
  <span id="what-survives-the-takeover" />[Change leaders](./log.md#what-survives-the-takeover),
  <span id="which-packet-reaches-b-first" />[reorder two packets](./log.md#which-packet-reaches-b-first)
  and <span id="how-fresh-is-the-balance" />[ask for a fresh balance](./log.md#how-fresh-is-the-balance).
- <span id="when-can-b-erase-a-vote" />[Can B erase a vote?](./checkpoint.md)
  <span id="what-if-the-promise-beats-the-checkpoint" />[Race a checkpoint against a promise](./checkpoint.md#what-if-the-promise-beats-the-checkpoint).
  <span id="what-if-every-voter-erases-the-vote" />[Erase every copy](./checkpoint.md#what-if-every-voter-erases-the-vote) and recover the winner.

[repo]: https://github.com/bringhurst/quorumkit
[drawing]: https://github.com/bringhurst/quorumkit/blob/master/lean/examples/paxos/Drawing.lean
[quorum]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/Quorum.lean
[acceptor]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/Acceptor.lean
[proposer]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/Proposer.lean
[learner]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/Learner.lean
[steps]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/History/Steps.lean
[simple]: https://lamport.azurewebsites.net/pubs/paxos-simple.pdf
[flex]: https://arxiv.org/abs/1608.06696
