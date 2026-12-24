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
lake env lean examples/paxos/Drawing.lean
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

A quorum of saved votes for the same proposal *chooses* the winner.
A [learner] can announce the result once it sees enough matching replies.
The power can fail between those two events. That's how Ada can win
without a receipt.

This is [Classic Paxos, §2][simple]. We used [Flexible Paxos, §3][flex]
to pick the two quorum sizes. For five cashiers, try three promises and
three votes. Which rule would you use if the cashier running the drawing
lost power every few minutes?

## What if somebody reports a higher vote?

Suppose Ada won ballot 1. B reports Ada at 1. D reports a vote from
ballot 6. We're preparing ballot 8. Can the name beside 6 be Bo?

Start at [the agreement proof][agreement]. Look for `predecessor`.
Every prepare quorum includes somebody who voted for Ada at 1. Their
promise for 8 prevents them from voting at 1 afterward. Their notebook
must already have a vote at least as recent as 1.

The [disk proof][disk] establishes that fact even when later votes
replace earlier ones. The [selection proof][selection] tells us the
highest reported vote lies between 1 and 8, including 1 and excluding 8.

So where did the proposal at 6 get its name? Ask the same question
about its prepare. Each step takes us to a smaller ballot. We must end
at 1, where the only proposal was Ada. That's the induction in `preserves`.

## Keep selling names

A drawing settles one question. Tomorrow we want to take orders all day.
Give each order a numbered place in the log, called a *slot*. A single
promise covers every slot. The proposer picks the highest reported vote
**separately for each slot**. This is [Multi-Paxos, §3][simple].

Suppose we know the name in slot 2 and have a hole in slot 1. Our receipt
shows the previous name. What could we print? Wait for slot 1. If a new
leader finds no vote there in its prepare quorum, it can propose a no-op.
That fills the hole and leaves the sign alone.

[The log proof][log] assumes each peer applies a consecutive list of
chosen values starting at slot 1. Agreement in each slot gives us the
same [prefix property][prefix] we use for [Raft](../raft/index.md).
A shorter list matches the beginning of a longer one.

## What did we prove?

Read `Execution` in [the agreement proof][agreement]. Membership stays
fixed. Each peer follows the disk rules through every restart. Messages
can arrive late, arrive twice or disappear. Every vote comes from a real
proposal. Every proposal uses genuine promises. The ballot owner keeps
one value per slot even across crashes.

Under those assumptions two chosen values in one slot agree. The proof
needs no clock. It leaves progress open. Two impatient cashiers can keep
starting higher ballots before either collects enough votes.

[Run the shop in C++](./shop.md) and cut the power before a vote gets back.
For small examples of individual rules, read [the Lean tests][tests].
For designs that change a rule, visit [the Paxos family](../protocols/paxos.md).

[repo]: https://github.com/bringhurst/quorumkit
[drawing]: https://github.com/bringhurst/quorumkit/blob/master/examples/paxos/Drawing.lean
[quorum]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/Quorum.lean
[acceptor]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/Acceptor.lean
[proposer]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/Proposer.lean
[learner]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/Learner.lean
[disk]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/History/Acceptor.lean
[selection]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/History/Selection.lean
[agreement]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/History/Agreement.lean
[log]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/History/Log.lean
[prefix]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Specification/ReplicatedLog.lean
[tests]: https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/Paxos.lean
[simple]: https://lamport.azurewebsites.net/pubs/paxos-simple.pdf
[flex]: https://arxiv.org/abs/1608.06696
