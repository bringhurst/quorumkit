---
sidebar_label: Checking the cashier
---

# Who else remembers Shirley?

B claims to have voted for *Shirley* in ballot four. A and C report
blank notebooks. D has gone home. B could be lying. Can the cashier
use this story to clear Shirley in ballot five?

With one faulty voter among four, three replies include at least two
honest ones. A particular fact on just one of those pages could still
be a lie. Ask for another witness.

## What goes on a page?

Read [*Byzantizing Paxos by Refinement*][paper], §§3 and 5, with the
June 2012 correction. In BPCon the voters help the cashier issue the
one instruction that [PCon](./pcon.md) allows in a ballot.

- A voter who sees a legal permission for Steve can **approve** Steve.
  This message is called 2av. An honest voter can approve only one name
  in each ballot.
- Three matching approvals in this shop let a voter **vote** for Steve.
  This message is called 2b. Count the votes when deciding who won.
- On a new prepare, each voter sends a **report** called 1b. It includes
  the latest vote and the latest approval **for each name**. The voter
  can remember approving Steve even if it never voted for Steve.

## Try to clear Shirley

[Run the examples][tests] from the checkout root:

```sh
lake build HistoryTests.Justification
```

The [permission check][rule] takes reports for the same drawing and
prepare ballot. It rejects a duplicate signer, an outsider, a report
from another prepare or a vote or approval at or above this ballot.
Try each of the two ways to clear a name:

1. **BP3a.** Find three reports with no vote. A and C give us two.
2. **BP3c.** Cite ballot four. Find three reports with no vote above
   four. Any vote at four must be for Shirley. ABC pass. Now find two
   different voters who report approving Shirley at four or later.
   B can tell us that story a hundred times. We still need another voter.

Suppose D comes back with an empty page. Now ACD let the cashier use
BP3a. As in PCon, clearing two names can be legal. The shop still needs
one instruction.

## Let the fourth page help

Try a different set of reports for ballot five. Cite ballot two for Steve.

| Voter | Last vote | Last approval for Steve |
| --- | --- | --- |
| A | Steve at 2 | 2 |
| B | None | None |
| C | None | None |
| D | Steve at 3 | 4 |

ABC pass the vote check. D voted too late to join them. A and D give
us the two approvals. This uses condition **(b′)** on page 9. A later
approval counts. Change D's approval to ballot one. What goes wrong?

At least one witness is honest. If A is honest, ballot two had a real
permission for Steve. If only D is honest among the witnesses, we can
cite ballot four in PCon. Every vote ABC reported is below four.
An honest approval at one would tell us too little about ballot two.

## Follow the proof

Fix the roster at `3f + 1` identities and the faulty set at no more
than `f`. [The proof][quorum] erases the faulty voters from each group
of `2f + 1`. These smaller groups still meet at an honest voter. They
are the quorums in the PCon drawing. A voter running the check sees
the full roster. It has no list of liars.

[`View.permits`][proof] proves that a passing justification for an
authorized proposal allows the corresponding PCon permission. It needs
three facts about each honest report: the voter made the promise, its
last vote covers every earlier vote, and each approval followed a legal
permission. It assumes nothing about the contents of a liar's report.

This lemma checks one step. The host must establish who sent each
report and which drawing it belongs to. A connection to the cashier
alone cannot prove what D signed. The check gives no guarantee that
the cashier will send enough evidence for anyone to finish.

## D approved Shirley. Can D vote for Steve?

Start over. The cashier sends D a permission for Shirley. A, B and C
get a permission for Steve. Each permission carries the same three
blank pages. Both pass. D approves Shirley first. What should D do
when it hears that the others approved Steve?

Run `lake build HistoryTests.Approvals` and follow [D's disk][testDisk].

1. D saves its approval for Shirley. A second permission in this
   ballot gets no approval from D.
2. D sees three matching approvals for Steve. These give D an
   instruction to vote for Steve. D saves that vote.
3. The next cashier asks for a report. D sends back its vote for
   Steve **and** its approval for Shirley.

Move the prepare between steps one and two. D now owes the new cashier
an empty vote column. The old approvals arrive too late. D's promise
prevents it from voting in the old ballot.

[The rules][disk] use positive ballots. Each voter remembers the highest
ballot it has acted in, the last vote and the latest approval per name.
Save the whole image before releasing a reply. A reboot starts from
that image. A voter that loses it has to stay offline.

What protects D from two different instructions? Give ABC to D and BCD
to A. Even if B signs twice, C appears on both lists. [`Recorded.one_approval`][book]
shows why C can approve only one name in this ballot, even after a
later approval replaces it on disk. [`View.one_instruction`][certificate]
uses that fact to prove the two instructions agree. A learner still
needs three matching **votes** to announce a result.

[certificate]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/BPCon/History/Certificate.lean
[book]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/BPCon/History/Acceptor.lean
[disk]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/BPCon/Acceptor.lean
[testDisk]: https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/Approvals.lean
[paper]: https://lamport.azurewebsites.net/pubs/web-byzpaxos.pdf
[tests]: https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/Justification.lean
[rule]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/BPCon/Justification.lean
[quorum]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/BPCon/History/Quorum.lean
[proof]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/BPCon/History/Justification.lean
