---
sidebar_label: PCon permissions
---

# PCon

PCon is a step in the proof of [BPCon](../bpcon/index.md). It separates
permission to propose a value from the instruction to vote for it.
Use this model to study how a proposer can give several clients
permission and still issue just one instruction per ballot.

<span id="can-the-cashier-clear-both-names" />

## Can the coordinator clear both names?

Alice submits *Steve* for the cover of the annual report. Bob submits
*Shirley*. A and B open their notebooks. Both pages are blank. The
coordinator clears both names. How many captions will the printer get?

Ask what **safe** means. Could an earlier ballot have settled on another
caption? Could it still do so if some old packets arrive? A and B both
promised to sit out the earlier ballots. That leaves C alone. Either
name is safe to propose.

The [Lean model][steps] follows §4 of Lamport's [*Byzantizing Paxos
by Refinement*][paper] with the June 2012 correction. Everyone follows
the rules below. We'll need a separate argument for a coordinator who can
[tell two stories](./faults.md).

## Which message spends the ballot?

Use one drawing with three voters and a majority of two. Give each
ballot one coordinator. Write every message in a notebook as soon as the
sender releases it. A message can arrive late, arrive twice or disappear.

| Phase | What goes in the notebook for ballot one |
| --- | --- |
| 1a | The coordinator asks for promises. |
| 1b | A and B promise to stop voting in earlier ballots. Each reports its last vote. |
| 1c | The coordinator clears Steve and Shirley. |
| 2a | The coordinator tells the voters to vote for Steve. This spends ballot one's only instruction. |
| 2b | A and B vote for Steve. Alice wins. |

Try [the three ballots][test] from the checkout root:

```sh
lake build HistoryTests.PCon
```

`both` clears both names. `first` settles on Steve. Try a second
instruction for Shirley in ballot one. The `unused` check fails.

## Why keep a permission when nobody voted?

Start ballot two. B and C answer. B voted for Steve. C never voted.
Now C receives the instruction from ballot one. Can C still use it?
C's promise rules it out. Look for `Enabled.frozen` in [the proof][proof].
It lets the proof read the earlier votes from the whole notebook.
A voter can report just the highest one.

The coordinator has two ways to clear a name:

- **P3a:** All the replies report no vote. Clear any proposed name.
- **P3c:** Find an earlier permission for the name. Each voter who
  answered must have sat out every ballot between that permission and
  this prepare. Anyone who voted in the cited ballot must have voted
  for that name.

Ballot one cleared Shirley too. B's vote rules out using that permission
in ballot two. The coordinator clears Steve and goes home before sending an
instruction. Nobody votes in ballot two.

Start ballot three with A and C. The coordinator can cite the permission
from ballot two. How does the proof get all the way back to Alice?
`Run.safe` follows each permission to a smaller ballot. Every set of
promises meets a voter who helped Alice win. That voter rules out P3a.
When the chain reaches Alice's ballot, the voter's answer fixes the name.

## What did Lean check?

`Run.agreement` proves that two chosen names agree in every finite run.
In one ballot they follow the same instruction. Across ballots the later
permission protects the earlier choice. `Chosen.keep` preserves that choice as
messages accumulate. `Run.validity` checks that the winner came from an
applicant. Here we require an authorized proposal at 1c. The paper sets
proposers aside in §2.1.

The proof needs fixed quorums that intersect and voters that remember
their promises and votes. It needs no clock. A ballot can still
stall if the coordinator leaves before sending 2a. Progress needs a working
coordinator, a quorum that can communicate and a break from higher ballots.

In §8 Lamport describes the TLA+ proof of how BPCon implements PCon and
a model check of how PCon implements Voting. This Lean proof goes from
PCon sends straight to agreement for one drawing. It makes no claim
about a running Byzantine service.

Now let B lie about the last vote. [Who else remembers Shirley?](./bpcon.md)

[paper]: https://lamport.azurewebsites.net/pubs/web-byzpaxos.pdf
[steps]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/BPCon/History/PCon/Steps.lean
[proof]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/BPCon/History/PCon.lean
[test]: https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/PCon.lean
