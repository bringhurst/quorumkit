---
sidebar_label: Two missing votes
description: Ask whether D and E could have settled a Fast Paxos drawing before the new cashier took over.
---

# What did D and E hear first?

Ada wants to name the Moon *Steve*. Bo wants *Shirley*. This time
the cashier opens a fast round. Each customer sends a name straight
to all five voters. Each voter saves the first name it hears.

The cashier goes home. Nobody has a receipt. A new cashier asks for
promises and learns three things:

- A voted for Steve.
- B voted for Shirley.
- C promised to sit out the old round. C never voted in it.

D and E haven't answered. Suppose three votes could settle the
drawing. What should the new cashier put on the sign?

## Try both stories

Give D and E to Ada. Now ADE have chosen Steve. Rewind and give D
and E to Bo. Now BDE have chosen Shirley. The new cashier saw exactly
the same answers both times.

Try requiring four votes to settle a fast round. Then change C's
answer to Steve. Predict which names could have won each time.
Run [the drawing][drawing] from the root of the checkout.

```sh
lake build QuorumKit.Paxos.History.Fast
lake env lean --run examples/paxos/Fast.lean
```

```text
Need 3, C: no vote, valid=false, Steve=true, Shirley=true
Need 4, C: no vote, valid=true, Steve=false, Shirley=false
Need 4, C: Steve, valid=true, Steve=true, Shirley=false
```

`valid` checks the voting rules. [The example][drawing] tries the
first rule on purpose. It asks which names are possible even when
the rule is unsafe. In the last line, ACDE might have chosen Steve.
The new cashier has to protect Ada's sale. Ada still needs a decision
before she can take a receipt home.

## Count the missing votes

Start with one drawing, a fixed group and honest voters. Each vote
survives a crash. The new cashier gets one genuine answer from each
voter in a prepare quorum. Each reports its latest vote and promises
to stop voting in earlier rounds. No clock tells us what D and E did.

Suppose the highest vote reported comes from a fast round. For each
name count the voters who reported **that name in that round**, then
add every missing voter. Can the sum reach the fast threshold? This
is [Observation 4 in Fast Paxos, §3.1][fast] for count quorums. See
[`Quorums.possible`][rules]. A reply with no vote adds nothing. It
takes a voter off the missing list.

Why can't two names pass? With four votes out of five, any two winning
lists share at least three voters. Any three promises include someone
from those three. That voter gave one answer. Both names have to match
it. Try the argument when the two lists are identical.

Write `N` for the group size, `P` for the prepare count, `C` for the
classic vote count and `F` for the fast vote count. Check both rules
from [Fast Flexible Paxos, equations 11–14][flex]:

- `P + C > N`. A new cashier hears from every winning classic quorum.
- `P + 2F > 2N`. Two fast quorums share at least `2F - N` names.
  A new cashier hears from someone in that overlap.

[Try every ordered pair of fast quorums][tests] and every prepare of
three on five voters. Three fast votes leave 180 of 1,000 triples with
no shared name. Four leave zero of 250.

## Follow the proof

In [the Lean proof][proof], `triple` finds the shared voter.
`possible_of_choice` keeps a winner when everyone in the overlap
reports the winning vote. `witness` finds an answer backing two possible
votes. `unique` concludes they're the same vote. `fast_pair` also finds
a common voter in any two fast quorums when nobody starts recovery.

These facts cover the quorum test. To use it in a drawing we still need
to trace the replies to disk, handle votes from other rounds and show
which proposals a coordinator can allow. The [direct log](./shop.md)
uses one proposer per ballot.

[drawing]: https://github.com/bringhurst/quorumkit/blob/master/examples/paxos/Fast.lean
[rules]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/Fast.lean
[proof]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/History/Fast.lean
[tests]: https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/Fast.lean
[fast]: https://www.microsoft.com/en-us/research/wp-content/uploads/2016/02/tr-2005-112.pdf
[flex]: https://arxiv.org/abs/2008.02671
