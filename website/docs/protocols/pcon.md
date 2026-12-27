---
sidebar_label: PCon permissions
---

# PCon

PCon is a step in the proof of [BPCon](../bpcon/index.md). It separates
permission to propose a value from the instruction to vote for it.
Use this model to study how a proposer can give several clients
permission and still issue just one instruction per ballot.

## Can the cashier clear both names?

Ada asks for *Steve*. Bo asks for *Shirley*. A and B open their
notebooks. Both pages are blank. Both customers hear the cashier say
“Your name is safe.” Did the cashier make a mistake?

Ask what **safe** means. Could an earlier ballot have sold the Moon
under another name? Could it still do so if some old packets arrive?
A and B both promised to sit out the earlier ballots. In a shop with
three voters, that leaves C alone. Either name is safe.

The [Lean model][steps] follows §4 of Lamport's [*Byzantizing Paxos
by Refinement*][paper] with the June 2012 correction. Everyone follows
the rules below. We'll need a separate argument for a cashier who can
[tell two stories](./faults.md).

## Which message spends the ballot?

Use one drawing with three voters and a majority of two. Give each
ballot one cashier. Write every message in a notebook as soon as the
sender releases it. A message can arrive late, arrive twice or disappear.

| Phase | What goes in the notebook for ballot one |
| --- | --- |
| 1a | The cashier asks for promises. |
| 1b | A and B promise to stop voting in earlier ballots. Each reports its last vote. |
| 1c | The cashier clears Steve. The cashier also clears Shirley. |
| 2a | The cashier tells the voters to vote for Steve. This spends ballot one's only instruction. |
| 2b | A and B vote for Steve. Ada wins. |

Try [the three ballots][test] from the checkout root:

```sh
lake build HistoryTests.PCon
```

`both` clears both names. `first` gives Ada the sale. Try a second
instruction for Shirley in ballot one. The `unused` check fails.

## Why keep a permission when nobody voted?

Start ballot two. B and C answer. B voted for Steve. C never voted.
Now C receives the instruction from ballot one. Can C still use it?
C's promise rules it out. Look for `Enabled.frozen` in [the proof][proof].
It lets the proof read the earlier votes from the whole notebook.
A voter can report just the highest one.

The cashier has two ways to clear a name:

- **P3a:** All the replies report no vote. Clear any proposed name.
- **P3c:** Find an earlier permission for the name. Each voter who
  answered must have sat out every ballot between that permission and
  this prepare. Anyone who voted in the cited ballot must have voted
  for that name.

Ballot one cleared Shirley too. B's vote rules out using that permission
in ballot two. The cashier clears Steve and goes home before sending an
instruction. Nobody votes in ballot two.

Start ballot three with A and C. The cashier can cite the permission
from ballot two. How does the proof get all the way back to Ada?
`Run.safe` follows each permission to a smaller ballot. Every set of
promises meets a voter who helped Ada win. That voter rules out P3a.
When the chain reaches Ada's ballot, the voter's answer fixes the name.

## What did Lean check?

`Run.agreement` proves that two chosen names agree in every finite run.
In one ballot they follow the same instruction. Across ballots the later
permission protects the earlier sale. `Chosen.keep` preserves a sale as
messages accumulate. `Run.validity` checks that the winner came from a
customer. Here we require an authorized proposal at 1c. The paper sets
proposers aside in §2.1.

The proof needs fixed quorums that intersect and voters that remember
their promises and votes. It needs no clock. A quiet shop can still
stall if the cashier leaves before sending 2a. Progress needs a working
cashier, a quorum that can communicate and a break from higher ballots.

In §8 Lamport describes the TLA+ proof of how BPCon implements PCon and
a model check of how PCon implements Voting. This Lean proof goes from
PCon sends straight to agreement for one drawing. It makes no claim
about a running Byzantine service.

Now let B lie about the last vote. [Who else remembers Shirley?](./bpcon.md)

[paper]: https://lamport.azurewebsites.net/pubs/web-byzpaxos.pdf
[steps]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/BPCon/History/PCon/Steps.lean
[proof]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/BPCon/History/PCon.lean
[test]: https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/PCon.lean
