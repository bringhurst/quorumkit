---
sidebar_label: The BPCon proof
description: Follow the Lean proof from two witnesses for a name to agreement between two applicants.
---

# Who else remembers Shirley?

B claims to have voted for *Shirley* in ballot four. A and C report
blank notebooks. D has gone home. B could be lying. Can the coordinator
use this story to clear Shirley in ballot five?

With one faulty voter among four, three replies include at least two
honest ones. A particular fact on just one of those pages could still
be a lie. Ask for another witness.

[Choose a cover caption](../bpcon/index.md) with four desks. Follow
one page through the proof to two receipts. Which parts can the
coordinator make up?

## What goes on a page?

Read [*Byzantizing Paxos by Refinement*][paper], §§3 and 5, with the
June 2012 correction. In BPCon the voters help the coordinator issue the
one instruction that [PCon](./pcon.md) allows in a ballot.

- A voter who sees a legal permission for Steve can **approve** Steve.
  This message is called 2av. An honest voter can approve only one name
  in each ballot.
- Three matching approvals here let a voter **vote** for Steve.
  This message is called 2b. Count the votes when deciding who won.
- On a new prepare, each voter sends a **report** called 1b. It includes
  one vote, the latest, if the voter ever voted. It also includes the
  latest approval **for each name**. C can remember approving Steve
  even if it never voted for Steve.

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

Suppose D comes back with an empty page. Now ACD let the coordinator use
BP3a. As in PCon, clearing two names can be legal. Only one name can go
on the instruction to vote.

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
report and which drawing it belongs to. A connection to the coordinator
alone cannot prove what D signed. The check gives no guarantee that
the coordinator will ever forward the reports.

## D approved Shirley. Can D vote for Steve?

Start over. The coordinator sends D a permission for Shirley. A, B and C
get a permission for Steve. Each permission carries the same three
blank pages. Both pass. D approves Shirley first. What should D do
when it hears that the others approved Steve?

Run `lake build HistoryTests.Approvals` and follow [D's disk][testDisk].

1. D saves its approval for Shirley. A second permission in this
   ballot gets no approval from D.
2. D sees three matching approvals for Steve. These give D an
   instruction to vote for Steve. D saves that vote.
3. The next coordinator asks for a report. D sends back its vote for
   Steve **and** its approval for Shirley.

Move the prepare between steps one and two. D now owes the new coordinator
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

## Drop the last votes

Let D and A vote for Steve. B signs for Steve too. Hide all three
votes from the applicants. B goes home and takes its notebook. Can the
next coordinator settle the drawing with just A, C and D?

<span id="can-the-shop-replace-a-lost-receipt" />

### Can the Registry replace a lost receipt?

[Run the two ballots][drawing] with `lake build HistoryTests.BPCon`.
Look at what the three voters report:

| Voter | Vote | Approval |
| --- | --- | --- |
| A | Steve | Steve |
| C | None | Steve |
| D | Steve | Shirley |

C has the approval we need. A and C witnessed Steve. Both votes in
the table say Steve. That lets the new coordinator clear Steve under BP3c.
ACD approve, vote and settle the drawing again. Now deliver the two
sets of votes to different applicants. Both learn Steve. [Make the two
receipts in C](../bpcon/receipt.md) to see which signatures change.

## Who signed the page?

Read A's answer to a prepare for ballot three. A last voted for Steve
in ballot two. It also approved Steve in ballot two and Shirley in
ballot one. C only approved Steve. What if the coordinator moves C's one
entry into the vote column?

Run `lake build HistoryTests.Reports`. [C's page][report-test] has a
zero just before its first entry. Change the zero to a one and check
the old signature. The bytes no longer match. The model checks the
bytes and assumes the host authenticates the signature.

A signed report uses the [same header as a vote](#could-bob-use-those-signatures-on-a-postcard)
through the ballot number. Use kind 3 and the new prepare ballot.
Then write these fields:

1. Write a one if the page has a vote, a zero otherwise.
2. Write the last vote if present, then the last approval for each name,
   newest approval first. Each entry starts with an eight-byte ballot and
   a two-byte length. Copy exactly that many bytes of the name.
3. Append the voter's number in one byte. Sign the whole page.

Use up to 16 different names per drawing and 1,024 bytes per name in
this profile. That leaves room for all the approvals and the last vote.
A longer history needs a different format. Never drop an approval to
make the page fit.

[`sameAnswer`][report-proof] proves that every valid signed page has
one reading. A voter signs reports, approvals and votes with both keys.
The message kind keeps those uses separate. `Pages.reports` checks that
every honest page in a permission came from its voter's disk. B can
still sign any story with B's own keys.

[report-test]: https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/Reports.lean
[report-proof]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/BPCon/History/Reports.lean

### Can A send its disk as a report?

A voted for Steve in ballot two. Its disk now has a floor of two and
a vote in two. A report for ballot two must describe the votes **before**
the promise. A report for ballot three can include the new vote.

Run `lake build HistoryTests.Images`. [The reader][records] checks the
two cases separately. A disk image starts with the local voter number
and the approval count, one byte each. It uses kind 4 and the floor in
the header. The vote flag and the entries follow the same layout as a
report. The whole image fits in 21,983 bytes.

Why count approvals again? Cut the power just before the last approval.
The remaining entries still make sense. The count tells A that the
image ends too soon. [Try every cut][cuts] of the sample image.

The store must protect the contents, rule out rollback and give one
writer the latest complete image for this voter. Stop if any of those
checks fail. A valid old image can pass every format check.
[`reopen`][reopen] proves that reading the saved bytes can only give
back the same drawing, voter, floor, last vote and approvals.

[records]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/BPCon/Native/Records.lean
[cuts]: https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/Images.lean
[reopen]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/BPCon/History/Records.lean

### Which bytes can D sign after a restart?

D approved Shirley. Before it votes, the desk closes for lunch.
A, B and C signed approvals for Steve. Can D use those three approvals
when it comes back?

Run `lake build HistoryTests.Saves`. [The coordinator][saves] reopens the
voter after every save. D can vote for Steve. It still has Shirley in
its approval column. C promises ballot two before it can vote. The
same three approvals arrive at C too late.

Each [voter action][actions] gives the host two byte strings. Save
`image.bytes` first. Then sign `text` with both of the voter's keys. A
failed check produces neither. Keep the drawing fixed, check the
applicant's proposal and authenticate every incoming signature.

[`promise_save`, `approval_save` and `vote_save`][publication] show
which steps add the new image and the matching statement to the same
history. `Published.reopen` connects the next disk read to those steps.
The test assumes the signatures verify. It checks what the voter can
do with those bytes.

[saves]: https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/Saves.lean
[actions]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/BPCon/Native/Save.lean
[publication]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/BPCon/History/Save.lean

### What if the power fails inside Save?

Suppose D's disk saved the vote and the call never returned. The next
coordinator can see a vote that D never got to sign. Recovery has to allow
for that vote. [Interrupt the C++ voter](../bpcon/receipt.md#what-if-the-power-fails-inside-save)
on both sides of the write. Which report will the new coordinator get?

## What does the proof erase?

In the [step model][steps], the faulty identities can sign anything
in their own names. The coordinator can try any prepare or permission,
including two conflicting permissions. An applicant must have proposed
the name. Each voter checks the proof that travels with a permission.
One way to meet that assumption is to sign each report separately and
send the signatures with the reports, as in [§6.1][paper].

[Map each step][mapping] to the PCon notebook. Count only the honest
signers. In this example B might sign anything, so A and C together
suffice for an instruction in that notebook.

| BPCon event | What PCon sees |
| --- | --- |
| Prepare (1a) | The same request. |
| Honest report (1b) | A promise that closes the lower ballots. |
| Checked permission (1c) | A legal PCon permission. |
| Honest approval (2av) | An instruction (2a) if it completes the first quorum of honest approvals for that ballot. |
| Honest vote (2b) | A vote following that instruction. |

A delayed message, a crash between saves or a rejected permission adds
nothing to the notebook. An approval that changes no instruction also
leaves it alone. [`Run.move`][refinement] proves this correspondence
for each step. `Run.projects` builds a legal PCon execution for every
finite run.

When an applicant presents three matching votes, their honest subset
settles the PCon drawing. `Learned.chosen` proves this direction. A
PCon decision alone tells the applicant too little. B might withhold
its signature. `Run.agreement` and `Run.validity` show that any two
certificates the applicants can receive agree and name a proposal.
`Learned.keep` protects an older receipt after later writes.

<span id="what-can-ada-announce" />

### What can Alice announce?

Let Alice announce Steve after checking the three votes from ABD. A
second set of votes arrives from ACD. Bob can use it to learn Steve.
Alice can check it again. Should she announce a second winner?

Run `lake build HistoryTests.Consensus HistoryTests.BPCon HistoryTests.Takeover`.
[The learner rule][one] records one announcement per learner. The
Registry must keep that record across a restart to make the same promise
after reboot. The voter disk alone has no record of Alice's announcement.

[`Run.consensus`][learn] checks the announced names against the applicant
proposals and proves they agree. The Registry can still receive no answer
at all. Compare [an ordinary Paxos drawing](../paxos/agreement.md#who-proposed-steve-first).
Both proofs use the same contract. Each starts with its own test for a
valid set of votes.

[one]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Specification/Consensus.lean
[learn]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/BPCon/History/Consensus.lean

<span id="could-bo-use-the-same-signatures-on-mars" />

## Could Bob use those signatures on a postcard?

The Registry picks a caption for a postcard. Bob asks for the winning
name. Mallory sends three votes from the annual report instead. Bob
knows all three signers. Both signatures on each vote are genuine.
Which bytes give Mallory away?

Run `lake build HistoryTests.Signed`. [The example][signed] gives A,
B and D the same bytes to sign, followed by each voter's own number.
The test uses sample fingerprints and assumes the signatures check
out. Change `book` to `card`, switch two seats or drop the last zero
byte of the name. Each change fails the [learner's check][native].

Here's how to read the shared bytes, in order. Write integers most
significant byte first.

| Field | Bytes |
| --- | --- |
| Domain, version and role | The 24 ASCII bytes `QuorumKit/BPCon/2/voter/` |
| Message kind | One byte, 1 for approval or 2 for vote |
| Group | One length byte and 1 to 255 bytes |
| Configuration number | Eight bytes |
| Voters | One count byte and a 64-byte fingerprint per voter, in seat order |
| Slot, then ballot | Eight bytes each |
| Name | All remaining bytes, up to 1,024. An empty name is legal. |

Use positive configuration, slot and ballot numbers. Each slot is a
separate drawing. Number the `3f + 1` voters from zero, up to 64 voters.
Take the group, configuration, keys and slot from Bob's request and the
Registry's trusted records.

Which keys go into C's fingerprint if C never voted? Use the two keys C
registered before the drawing. Check ownership and validity at enrollment.
Give each key just one seat. Hash the 32 raw Ed25519 public key bytes
followed by the 1,952 raw ML-DSA-65 public key bytes with SHA3-512.
Changing C's keys changes what A, B and D sign.

[`sameSubject`][bytes] proves that a valid body has only one reading.
The proof assumes each fingerprint identifies the enrolled keys and both
signatures authenticate that body plus one byte naming the signer. An
honest signer saves before signing. `Signatures.learned` uses those
assumptions to turn a successful check into a BPCon decision.
The signer numbers must come in increasing order. A second copy of B's
signature can't help. This proves who won. It tells Bob nothing about
which caption the printer used.

[signed]: https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/Signed.lean
[native]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/BPCon/Native/Encoding.lean
[bytes]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/BPCon/History/Native.lean

### Check a receipt offline

Who chose the keys? If Bob trusts a list of keys chosen by the coordinator,
the coordinator can sign the whole thing alone. Start with the list
Bob trusted when he entered. [Run the C verifier](../bpcon/receipt.md#check-a-receipt-offline)
or [check both drawings in Java](../java/verify.md).

<span id="which-bytes-can-ada-throw-away" />

### Which bytes can Alice throw away?

The proof talks about the name that passed the check. What happens if
Alice reads it from a buffer the network has already filled again? [Try
reusing the buffer in C++](../bpcon/receipt.md#which-bytes-can-alice-throw-away).

## Where does the argument stop?

[Section 8][paper] compares the sets of chosen values in TLA+. The
authors report a TLAPS proof of the BPCon to PCon refinement and
the implication about chosen values. They list finite-set assumptions
and temporal steps outside that check. They used TLC to check PCon
against Voting. Here Lean checks finite histories, including the set
arithmetic. We prove agreement and proposal validity directly in PCon.

This model assumes one fixed roster, at most `f` faulty identities
throughout the drawing, honest applicants and transferable signatures
for this drawing. A returning voter needs its latest complete disk and
one writer for its identity. Key theft and disk rollback break those
assumptions. The proof covers safety without a clock. It assumes the
signature checks work.

To finish, give an honest coordinator a fresh ballot and a long enough
turn without a higher prepare. The coordinator needs to find a legal set
of reports and get that same proof to the voters. Allow enough honest
voters to process the messages, save their answers and deliver the
approvals and votes. A system using timeouts for this needs eventual
limits on delay and processing time. A faulty coordinator that can keep
opening higher ballots can keep everyone waiting. See §6, BL1 and BL2.

### What if A forgets a promise?

A signs a blank page, reboots and votes in a ballot it promised to
skip. Which part of `View.permits` fails now? [Search for the first
pair of conflicting receipts](../bpcon/replay.md) with one old disk.

<span id="what-would-the-signatures-tell-ada" />

### What would the signatures tell Alice?

The old disk still belongs to A. Its key still works. [Replay the
two ballots with signed votes](../bpcon/replay.md#what-would-the-signatures-tell-alice)
and predict how many receipts will pass.

[drawing]: https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/BPCon.lean
[steps]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/BPCon/History/Steps.lean
[mapping]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/BPCon/History/Mapping.lean
[refinement]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/BPCon/History/Refinement.lean
[certificate]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/BPCon/History/Certificate.lean
[book]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/BPCon/History/Acceptor.lean
[disk]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/BPCon/Acceptor.lean
[testDisk]: https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/Approvals.lean
[paper]: https://lamport.azurewebsites.net/pubs/web-byzpaxos.pdf
[tests]: https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/Justification.lean
[rule]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/BPCon/Justification.lean
[quorum]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/BPCon/History/Quorum.lean
[proof]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/BPCon/History/Justification.lean
