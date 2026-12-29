---
sidebar_label: Quorums and registers
description: Choose two winners in a broken Paxos drawing, then try a grid, weighted votes and a read that writes back.
---

# Will two copies do?

The Registry can reach two of its five desks. Alice wants the last
inspection berth on the ferry. Bob wants it too. Can two votes settle
the drawing? What happens when a third desk tries to recover the result?

## One drawing

Give this drawing its own instance of [Paxos][classic]. There can be
many attempts to settle the result. Each attempt gets a unique number,
called a *ballot*. The five computers are *acceptors*.

1. **Prepare.** Ask a quorum to promise to ignore lower ballots. Each
   acceptor reports its highest accepted ballot and the name on it, if any.
2. **Accept.** If anyone reported a name, propose the name from the
   highest reported ballot. Otherwise we can propose a new winner. Stick
   to one proposal for this ballot. A quorum accepting it chooses the winner.

An acceptor rejects an accept request below a ballot it has promised.
It must remember its promise and highest accepted proposal across any
restart we allow.

Try three replies to prepare and two to accept. Watch what happens when
the proposer loses power before telling anyone the result.

| Ballot | Prepare | Accept |
| --- | --- | --- |
| 1 | A, B, C report no votes | A, B accept Alice |
| 2 | C, D, E report no votes | D, E accept Bob |

C made two promises in increasing order. C never accepted Alice. Every
computer followed our rules and **both applicants won the same berth**.

### Change just one number

Keep two acceptances. How many replies would the next proposer need to
prepare a ballot without missing A and B?

Four. Even if we leave A out, we have to ask B. In this run B reports
Alice, so the next proposer has to propose Alice too. With more ballots, the
argument needs an extra step: prove that every intervening higher
proposal also preserves a value already chosen. See [Paxos Made Simple,
§2.2][classic]. [Run the drawing in Lean](../paxos/index.md) and
follow the proof back to the votes for Alice.

[Flexible Paxos][flexible] asks which pairs of quorums need to meet.
Every later prepare quorum must intersect every earlier accept quorum.
Two accept quorums can be disjoint under the ballot rules above.

| Five acceptors | Prepare | Accept |
| --- | --- | --- |
| Two majorities | 3 of 5 | 3 of 5 |
| Ask four on takeover | 4 of 5 | 2 of 5 |
| Our broken drawing | 3 of 5 | 2 of 5 |

When any set of the given size works, the two counts have to add up to
more than five. With a stable leader, [Multi-Paxos](./logs.md) can use
one prepare for many drawings. Now the middle row looks attractive.
We can keep accepting with three machines down. Lose the leader with
only three acceptors reachable and we'll wish we had picked the first row.

### Try it without counting

Arrange six acceptors like this:

```text
A   B   C
D   E   F
```

Prepare with a whole row. Accept with a whole column. Every row meets
every column, even though two plus three is less than six. Which two
failures would stop every new prepare and still leave two columns?

Take out A and D. This is a [grid quorum][flexible]. It matters *which*
computers fail. Put an entire column on one power strip and try again.

## One sign

Alice posts the next goose due for inspection on three noticeboards.
She changes the name after every inspection. We need a **register**
that readers can treat as one board.

In the single-writer [ABD algorithm][abd], named for Attiya, Bar-Noy and
Dolev, Alice numbers her writes. A write stores a higher version with a
majority. A reader asks a majority for their versions and picks the
highest. There's one more step. Can you find it?

1. A, B and C all say *Gale* at version 1.
2. Alice starts writing *Steve* at version 2. Only A has heard so far.
3. Bob reads A and B. He sees *Steve* and goes to find Steve.
4. Carol reads B and C after Bob leaves. She sees *Gale*.

Alice's write overlaps both reads. We could put her write before Bob's
read to explain *Steve*. Where could we then put Carol's read?
It started after Bob finished. [Linearizability][linear] asks for an
order that explains the answers and respects that real-time constraint.

**Bob writes back** the highest version he saw and waits for a majority
before replying. Replicas keep the higher version. The next majority
must include somebody with version 2 or later. The reader helped finish
a write. Nobody elected a leader. [Run both versions in Lean](../abd/index.md)
and follow the shared server through the proof.

Here are three more ways to keep a sign:

- [Gifford's weighted voting][weighted] gives copies different weights.
  Read and write weights must sum to more than the total, and two write
  quorums must meet. Look for the version numbers and concurrency control
  that give the overlap meaning.
- [RAMBO][rambo] lets the computers holding the register change. While
  configurations overlap in time, operations may need to consult several
  of them. Retiring an old configuration is part of the protocol.
- [CASPaxos][cas] lets the caller transform the state it finds. A proposer
  recovers a value, runs a side-effect-free function and proposes the
  result. It can keep the current sign without a log of every rename.

### Can we build the drawing out of signs?

Give two clerks as many atomic read/write registers as they want.
Can they choose a winner even if either clerk stops at any instruction?
Require each clerk who keeps taking steps to finish in a finite number
of its own steps, regardless of what the other does. That's *wait-freedom*.

[Herlihy's consensus hierarchy][hierarchy] gives a surprising answer in
the deterministic shared-memory model. Registers alone can't do it for
two. A single atomic compare-and-swap can do it for any number: try to
replace a blank with your candidate, then read the winner. Nobody ever
clears the sign. The progress guarantee on that primitive matters just
as much as its name.

## Corrections

Carol and Dave check the annual report. Carol finds a spelling mistake
and Dave finds a missing date. Must they agree on which typo came first?

For a growing set, **union** will do. A [state-based CRDT][crdt] can
merge copies in either order, even repeatedly. Once both copies have
received all the updates, both contain both corrections. Until then
the two sets can each contain a correction the other lacks.

[Lattice agreement][lattice] asks for something stronger at decision
time. For sets, each answer must include its own input, contain only
proposed items and be comparable to every other answer by inclusion.
`{spelling}` and `{spelling, date}` can both be answers. `{spelling}`
and `{date}` can't.

One last trap: [Dynamo, §4.6][dynamo] uses a *sloppy quorum*. A substitute
can hold a write for an unreachable home replica. Before doing arithmetic
on read and write counts, check that both operations drew their replies
from the same set of machines.

[Give every correction a number.](./logs.md) What can a new leader
recover if correction 8 arrives before correction 7?

[classic]: https://lamport.azurewebsites.net/pubs/paxos-simple.pdf
[flexible]: https://arxiv.org/abs/1608.06696
[abd]: https://groups.csail.mit.edu/tds/papers/Attiya/JACM95.pdf
[linear]: https://doi.org/10.1145/78969.78972
[hierarchy]: https://doi.org/10.1145/114005.102808
[weighted]: https://doi.org/10.1145/800215.806583
[rambo]: https://groups.csail.mit.edu/tds/papers/Lynch/disc02-rambo.pdf
[cas]: https://arxiv.org/abs/1802.07000
[crdt]: https://inria.hal.science/inria-00555588/document
[lattice]: https://arxiv.org/abs/1807.11557
[dynamo]: https://www.allthingsdistributed.com/files/amazon-dynamo-sosp2007.pdf
