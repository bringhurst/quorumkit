---
slug: /paxos
sidebar_label: Paxos
description: Use Paxos to choose one value or Multi-Paxos to order a log of commands. See how a new proposer recovers a decision.
---

# Paxos

The ferry has one inspection berth. Alice and Bob each have an
appointment for it. Both appointments say Monday at nine.

Use Paxos to pick one name. If the desk that took the votes loses
power, another desk can finish the drawing. The first result must
stand even if nobody got a receipt.

## Who won the drawing?

Five desks keep a notebook each. Give each attempt a number called a
*ballot*. Classic Paxos asks a majority of desks to make a promise
before the first vote. A majority voting for the same proposal settles
the result. Each set of desks that can complete a step is a *quorum*.

Try [Flexible Paxos](./grid.md). Ask for **four promises** to start a
ballot. Let **two votes** settle it. A desk can count its own notebook.

The north office draws Alice. The north office A and the front desk B
both save her name. The lights go out at A before B's reply arrives.

The ferry office C tries again. It draws Bob.

Can C give Bob the berth? Cover A's notebook. Pick four desks that
can still answer. How many remember Alice?

## Try it in Lean

From the [repository root][repo], run:

```sh
lake build QuorumKit.Paxos QuorumKit.Paxos.History
lake env lean lean/examples/paxos/Drawing.lean
```

```text
some { ballot := 2, value := "Alice" }
```

Open [the drawing][drawing]. The ferry office asks desks 2 through 5.
Only the front desk reports Alice. The other three have blank pages.

B has no way to tell C whether its vote was the only one. C has to
pick a name that works even if A voted too. So it proposes Alice in
ballot 2. The output shows that proposal. C still needs two votes.

Now change the prepare count from four to three. C could ask C, D and E
and miss both votes. The [quorum check][quorum] rejects that rule.
[Try a few other counts](../protocols/quorums.md#one-drawing).

## Which notebook do we trust?

Each ballot belongs to one proposer. That proposer can use the number
for only one name in this drawing.

1. **Prepare.** Ask for a promise to refuse smaller ballots. Each
   [acceptor] saves its promise before replying. The reply includes its
   most recent vote, if it has one.
2. **Accept.** The [proposer] collects enough promises for this ballot.
   It copies the name from the highest vote in those replies. If all the
   replies are blank, it can use the name it drew. Each acceptor checks
   its promise and saves its vote before replying.

What if B answers twice? Keep one reply from each authenticated sender.
[The proposer][proposer] checks the whole table in `Promise.validBatch`.
A second row from B fails the check even if the other rows give C a
quorum. Each vote must come from an earlier ballot. B can vote again
before C gets the reply. See `Reached.valid_batch` in [the step proof][steps]
for why B's original reply still passes.

A quorum of saved votes for the same proposal *chooses* the winner.
A [learner] can announce the result once it sees enough matching replies.
Alice won as soon as B saved its vote. Nobody had to see the reply.

This is [Classic Paxos, §2][simple]. We used [Flexible Paxos, §3][flex]
to pick the two quorum sizes. For five desks, try three promises and
three votes. Which rule would you use if the proposer
lost power every few minutes?

## Run a log

Multi-Paxos gives each request a numbered slot in a log. A leader can
reuse one prepare across many slots. Each slot needs its own votes.
What should the printer do if the answer for slot 2 arrives first?

- [C and C++: Lose a reply](./takeover.md), then [cut the power](./power.md).
- [Java: Open two desks](../java/cashiers.md), [check the balance](../java/balance.md),
  [retry a charge](../java/retry.md) and [save the till](../java/checkpoint.md).

## Change one rule

- <span id="what-if-a-and-d-share-a-power-cord" />[Flexible Paxos](./grid.md) can name the voters in each quorum.
  <span id="can-two-different-columns-choose-different-names" />[Let two columns vote](./grid.md#can-two-different-columns-choose-different-names),
  <span id="what-if-e-has-already-erased-the-vote" />[erase a vote](./grid.md#what-if-e-has-already-erased-the-vote)
  or <span id="can-we-check-the-masks-another-way" />[check the voting sets in C](./grid.md#can-we-check-the-masks-another-way).
  [Lose a column in Java](../java/grid.md).
- [Fast Paxos](./fast.md) lets applicants propose directly to voters.
  [Race two proposals in Java](../java/fast.md).
- [Ring Paxos](./ring.md) sends the name from voter to voter.
  [Follow the ring in Java](../java/ring.md).

## Follow the proof

- <span id="what-if-somebody-reports-a-higher-vote" />[Can a later ballot pick Bob?](./agreement.md)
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
