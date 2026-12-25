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

## Drop the last votes

Let D and A vote for Steve. B signs for Steve too. Hide all three
votes from the customers. B goes home and takes its notebook. Can the
next cashier settle the drawing with just A, C and D?

[Run the two ballots][drawing] with `lake build HistoryTests.BPCon`.
Look at what the three voters report:

| Voter | Vote | Approval |
| --- | --- | --- |
| A | Steve | Steve |
| C | None | Steve |
| D | Steve | Shirley |

C has the approval we need. A and C witnessed Steve. Both votes in
the table say Steve. That lets the new cashier clear Steve under BP3c.
ACD approve, vote and settle the drawing again. Now deliver the two
sets of votes to different customers. Both learn Steve.

### Who signed the page?

Read A's answer to a prepare for ballot three. A last voted for Steve
in ballot two. It also approved Steve in ballot two and Shirley in
ballot one. C only approved Steve. What if the cashier moves C's one
entry into the vote column?

Run `lake build HistoryTests.Reports`. [C's page][report-test] has a
zero just before its first entry. Change the zero to a one and check
the old signature. The bytes no longer match. The model checks the
bytes and assumes the host authenticates the signature.

A signed report uses the [same header as a vote](#could-bo-use-the-same-signatures-on-mars)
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
one reading. A voter uses the same key for reports, approvals and votes.
The message kind keeps those uses separate. `Pages.reports` checks that
every honest page in a permission came from its voter's disk. B can
still sign any story under B's own key.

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
report. The whole image fits in 19,935 bytes.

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

D approved Shirley. Before it votes, the shop closes for lunch.
A, B and C signed approvals for Steve. Can D use those three approvals
when it comes back?

Run `lake build HistoryTests.Saves`. [The cashier][saves] reopens the
voter after every save. D can vote for Steve. It still has Shirley in
its approval column. C promises ballot two before it can vote. The
same three approvals arrive at C too late.

Each [voter action][actions] gives the host two byte strings. Save
`image.bytes` first. Then sign `text` with the local voter's key. A
failed check produces neither. Keep the drawing fixed, check the
customer's proposal and authenticate every incoming signature.

[`promise_save`, `approval_save` and `vote_save`][publication] show
which steps add the new image and the matching statement to the same
history. `Published.reopen` connects the next disk read to those steps.
The test assumes the signatures verify. It checks what the voter can
do with those bytes.

[saves]: https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/Saves.lean
[actions]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/BPCon/Native/Save.lean
[publication]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/BPCon/History/Save.lean

### Can the shop replace a lost receipt?

The cashier gets three votes in ballot 258. The printer eats the
receipt. B leaves. Can the next cashier print the winning name with
A, C and D? Guess which of those three never voted in ballot 258.

Run [the C voters][cashiers] with OpenSSL 3 or later:

```sh
cmake -S tests -B build/receipt -DQUORUMKIT_BUILD_BPCON=ON
cmake --build build/receipt --target bpcon_voter bpcon_full
./build/receipt/bpcon_voter
./build/receipt/bpcon_full
```

```text
Ballot 258: 6 bytes for Steve
Ballot 259: 6 bytes for Steve
Voter 63: 19935 bytes on disk, 19934 bytes to sign
```

C promised ballot 259 before the last approvals arrived. The cashier
still got a vote from D, who had approved Shirley. Look at `settle`.
The votes from ABD give us the exact [Go receipt][fixture], down to
the last signature. For ballot 259 we need C's approval from 258.
A and C back Steve. This time ACD vote and the cashier checks a new
receipt with the [offline verifier](#check-a-receipt-offline).

To follow one [voter][voter] through those calls, include
`quorumkit/bpcon.h` and link `QuorumKit::BPConC`:

1. Give each signing identity one writer. Save the result of
   `quorumkit_bpcon_create` once for a new drawing. Use
   `quorumkit_bpcon_reopen` on the latest image to check the owner and
   drawing and read the ballot numbers. A missing disk stops the voter.
2. Ask `quorumkit_bpcon_prepare` for a higher ballot. Collect signed
   reports and check the customer proposal. Pass both to
   `quorumkit_bpcon_approve`. Use prior ballot zero for BP3a or the
   ballot you want to cite for BP3c. The voter checks every signature
   and the meaning of every page. Try sending the Moon pages to Mars.
3. Pass matching approval signatures to `quorumkit_bpcon_cast` in
   increasing voter order. Each voter checks them against the same
   drawing, ballot and name. A higher promise can still stop the vote.

Only `QUORUMKIT_BPCON_READY` gives you a new result. For each promise,
approval and vote, publish the first `save.image.size` bytes of
`save.image.bytes`. Then sign the first `save.size` bytes of `save.text`.
Stop if the save fails. The example keeps the disk in memory and uses
public test seeds. A deployment needs durable storage and private keys.

[Fill a page][full] with 16 names that differ only in the last byte.
A seventeenth name gets no approval. The voter can still approve a
known name in a later ballot. A permission carries at most one signed
page per voter. A page holds no other signed statements.

[cashiers]: https://github.com/bringhurst/quorumkit/blob/master/tests/c/bpcon/voter.c
[voter]: https://github.com/bringhurst/quorumkit/blob/master/c/src/bpcon/voter.c
[full]: https://github.com/bringhurst/quorumkit/blob/master/tests/c/bpcon/full.c

### What does the proof erase?

In the [step model][steps], the faulty identities can sign anything
in their own names. The cashier can try any prepare or permission,
including two conflicting permissions. The customer must have proposed
the name. The shop checks the proof that travels with a permission.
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

When a customer presents three matching votes, their honest subset
settles the PCon drawing. `Learned.chosen` proves this direction. A
PCon decision alone tells the customer too little. B might withhold
its signature. `Run.agreement` and `Run.validity` show that any two
certificates the customers can receive agree and name a proposal.
`Learned.keep` protects an older receipt after later writes.

### What can Ada announce?

Let Ada announce Steve after checking the three votes from ABD. A
second set of votes arrives from ACD. Bo can use it to learn Steve.
Ada can check it again. Should she announce a second winner?

Run `lake build HistoryTests.Consensus HistoryTests.BPCon HistoryTests.Takeover`.
[The learner rule][one] records one announcement per learner. The
shop must keep that record across a restart to make the same promise
after reboot. The voter disk alone has no record of Ada's announcement.

[`Run.consensus`][learn] checks the announced names against the customer
proposals and proves they agree. The shop can still receive no answer
at all. Compare [an ordinary Paxos drawing](../paxos/index.md#who-proposed-steve-first).
Both proofs use the same contract. Each starts with its own test for a
valid set of votes.

[one]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Specification/Consensus.lean
[learn]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/BPCon/History/Consensus.lean

### Could Bo use the same signatures on Mars?

A cashier hands Bo the votes from the Moon shop. Bo checks all three
signatures. They pass. What if he asked about the Mars drawing?

Run `lake build HistoryTests.Signed`. [The example][signed] gives A,
B and D the same bytes to sign, followed by each voter's own number.
The test uses labels for public keys. It assumes the signatures check
out. Change `moon` to `mars`, switch two keys or drop the last zero
byte of the name. Each change fails the [learner's check][native].

Here's how to read the shared bytes, in order. Write integers most
significant byte first.

| Field | Bytes |
| --- | --- |
| Domain, version and role | The 24 ASCII bytes `QuorumKit/BPCon/1/voter/` |
| Message kind | One byte, 1 for approval or 2 for vote |
| Group | One length byte and 1 to 255 bytes |
| Configuration number | Eight bytes |
| Voters | One count byte and 32 bytes per public key, in voter order |
| Slot, then ballot | Eight bytes each |
| Name | All remaining bytes, up to 1,024. An empty name is legal. |

Use positive configuration, slot and ballot numbers. Each slot is a
separate drawing. Number the `3f + 1` voters from zero, up to 64 voters.
The shop must know which key belongs to each voter. Enroll one distinct
key per identity. Take the group, configuration, keys and slot from
Bo's request and the shop's trusted records.

[`sameSubject`][bytes] proves that a valid body has only one reading.
The host checks a signature on that body plus one byte naming the
signer. An honest signer saves before signing. `Signatures.learned`
uses those assumptions to turn a successful check into a BPCon decision.
The signer numbers must come in increasing order. A second copy of B's
signature can't help. This proves who won. Charging the customer's
account still needs an order and a receipt from the till.

[signed]: https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/Signed.lean
[native]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/BPCon/Native/Encoding.lean
[bytes]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/BPCon/History/Native.lean

### Check a receipt offline

Ada goes home with a copy of the Moon receipt. She knows the name of
the shop, the configuration number, the list of voter keys and the slot
she entered. Can she check the result with the network unplugged?

Install the OpenSSL development package (version 3 or later). Run
[the C example][verify] from the checkout root:

```sh
cmake -S tests -B build/receipt -DQUORUMKIT_BUILD_BPCON=ON
cmake --build build/receipt --target bpcon_c bpcon_sign
./build/receipt/bpcon_c
./build/receipt/bpcon_sign
```

```text
Moon ballot 258: Steve
Two copies of B: rejected
```

The [test receipt][fixture] comes from Go's `crypto/ed25519`. The
winning name includes a final zero. The C example changes each byte in
turn and tries every shorter length. Then it replaces D's signed vote
with another copy of B's. The [second example][sign] signs a receipt
with all 64 voters. Try sending four real approvals to the learner.
Which check fails?

To use the [installed library](../how-to/build-and-test.md#check-a-signed-decision),
link `QuorumKit::BPConC` and include `quorumkit/bpcon.h`. Pass the
trusted drawing, the untrusted receipt and space for the answer to
[`quorumkit_bpcon_verify`][c]. Use the answer only on
`QUORUMKIT_BPCON_VERIFIED`. The verifier copies the ballot and value
into the answer. You can release the inputs after the call.

A receipt starts with one signer count byte. Next come the shared bytes
above. The final `65 × count` bytes hold pairs in increasing order of
voter number. Each pair carries one voter byte and 64 bytes of Ed25519
signature on the shared bytes followed by that voter byte. A receipt
can use up to 7,539 bytes. It contains no other receipts.

[The verifier][checker] checks the lengths before reading the ballot
or the name. Lean rebuilds the body and checks the quorum. OpenSSL
checks every signature, including any beyond the first quorum. The shop
must enroll valid, distinct keys and protect the signing keys. A signed
decision tells Ada who won. It cannot tell her whether the shop has
already charged her.

### Which bytes can Ada throw away?

Give a [C++ cashier][cpp] a `Drawing` from the shop and a `Certificate`
pointing into a network buffer. When can the network reuse the buffer?

```sh
cmake -S tests -B build/receipt -DQUORUMKIT_BUILD_BPCON=ON
cmake --build build/receipt --target bpcon_cpp
./build/receipt/bpcon_cpp
```

```text
moon slot 3: 6 verified bytes
```

Link `QuorumKit::BPCon` and include `quorumkit/bpcon/verifier.hpp`.
Call `quorumkit::bpcon::Verify(drawing, certificate)`. Once the call
returns, the network can overwrite the buffer. Use `std::get_if` on
the result to look for a `VerifiedDecision`. It owns a copy of the
drawing, ballot and winning name. A `Rejection` tells you which check
failed. [The example][take] clears the key list and fills the network
buffer with zeros. Ada still has all six bytes, including the final zero.

[Try it in Java](../java/verify.md). What happens when the same four
voters work at the Mars shop?

### What if the power fails inside Save?

A is ready to vote. Its disk reports an error. The last write might
already have reached the disk. Should A sign? What will A tell the next
cashier if the new vote survived?

Run [the C++ voters][desk] with the build from the previous example:

```sh
cmake --build build/receipt --target bpcon_desk
./build/receipt/bpcon_desk
```

```text
ABD: 385 bytes match the Go receipt
ACD: Steve after all 12 power cuts
```

Follow `PowerCut`. A promises, approves and votes. Try losing power
before and after each save and before and after each signature. For all
four cuts during the vote, C and D have already voted for Steve. A
reopens its disk and joins them in ballot 259. The new cashier can
clear Steve whether A reports the old vote or an empty vote column.

Include [`quorumkit/bpcon/voter.hpp`][voter-cpp] and link `QuorumKit::BPCon`.
Give `Voter::Create` a drawing, an `Identity` and a function that checks
the name against authenticated orders for that drawing. Try dropping
the last zero from Steve. The blank pages still pass. The order check
returns false and A refuses to approve.

`Identity` ties the disk to one signing key. `Voter` borrows it until
close. The host must prevent a second writer from using the same key
and disk, including in another process. `Save` must wait for stable
storage. Only then can `Sign` run. An exception stops the voter. Use
`Voter::Reopen` only when `Load` can return the latest complete image.
Keep the voter offline if the disk went missing or may have rolled back.

`GetStatus` shows the floor, the last approval and vote ballots and the
number of approval entries. `Pack` puts the votes into one receipt. Try
packing B's vote twice. `Verify` rejects the receipt. Check every receipt
before showing a customer the winner.

[desk]: https://github.com/bringhurst/quorumkit/blob/master/tests/cpp/bpcon/voter.cpp
[voter-cpp]: https://github.com/bringhurst/quorumkit/blob/master/cpp/include/quorumkit/bpcon/voter.hpp
[cpp]: https://github.com/bringhurst/quorumkit/blob/master/cpp/include/quorumkit/bpcon/verifier.hpp
[take]: https://github.com/bringhurst/quorumkit/blob/master/tests/cpp/bpcon/verifier.cpp
[c]: https://github.com/bringhurst/quorumkit/blob/master/c/include/quorumkit/bpcon.h
[checker]: https://github.com/bringhurst/quorumkit/blob/master/c/src/bpcon/verify.c
[verify]: https://github.com/bringhurst/quorumkit/blob/master/tests/c/bpcon/verify.c
[fixture]: https://github.com/bringhurst/quorumkit/blob/master/tests/c/bpcon/fixture.h
[sign]: https://github.com/bringhurst/quorumkit/blob/master/tests/c/bpcon/sign.c

### Where does the argument stop?

[Section 8][paper] compares the sets of chosen values in TLA+. The
authors report a TLAPS proof of the BPCon to PCon refinement and
the implication about chosen values. They list finite-set assumptions
and temporal steps outside that check. They used TLC to check PCon
against Voting. Here Lean checks finite histories, including the set
arithmetic. We prove agreement and proposal validity directly in PCon.

This model assumes one fixed roster, at most `f` faulty identities
throughout the drawing, honest customers and transferable signatures
for this drawing. A returning voter needs its latest complete disk and
one writer for its identity. Key theft and disk rollback break those
assumptions. The proof covers safety without a clock. It assumes the
signature checks work.

To finish, give an honest cashier a fresh ballot and a long enough
turn without a higher prepare. The cashier needs to find a legal set
of reports and get that same proof to the voters. Allow enough honest
voters to process the messages, save their answers and deliver the
approvals and votes. A system using timeouts for this needs eventual
limits on delay and processing time. A faulty cashier that can keep
opening higher ballots can keep the shop waiting. See §6, BL1 and BL2.

## What if A forgets a promise?

A signs a blank page for ballot two. Power fails. A comes back with
its old disk. A delayed instruction for ballot one arrives. Can the
cashier still trust that blank page?

Run [the two-ballot search][race]. It uses symbolic signatures. It
links no driver code.

```sh
cmake -S tests -B build/drawing
cmake --build build/drawing --target byzantine_drawing
./build/drawing/byzantine_drawing
```

Start with three blank reports from ACD in ballot one. The cashier can
clear Steve and Shirley. B can sign either name or both throughout the
drawing. A, C and D each have one approval and one vote in each ballot.
The search can interleave a second prepare with any of these actions.

- A step can save an approval, a vote or a promise for ballot two.
  Signing the page goes with the save. A higher ballot closes the first
  one at that voter. A signed page stays available even after the voter
  moves on.
- Try every relay of three distinct matching approvals to a voter and
  every relay of three matching votes to a customer. A relay takes one
  step with its delivery. Ada collects a receipt for Steve and Bo for
  Shirley. Each can finish once. Any delivery can wait or go missing.
- In ballot two, ask whether **any** set of available pages lets the
  voter approve a name. B can always help most by reporting no vote
  and an approval for that name. Check this shortcut against all 12
  combinations of B's vote and approvals, plus silence. Give each honest
  voter nine possible pages. Try all eight sets of honest respondents
  and both names. That's `9 × 9 × 9 × 8 × 2 = 11,664` comparisons.

The checker counts honest signatures on disk after every step. Two
honest votes for a name could let B complete a receipt. The search
checks for competing choices even when no customer has seen a vote.
It visits 55,972 states, 213,280 transitions and 1,844 terminal states.
The greatest depth is 16. There are zero cutoffs.

Break one rule at a time. Keep going until both customers have receipts:

1. **Count B twice.** C and D vote for Steve. B signs too. The next
   cashier uses the blank pages A, B, B to clear Shirley. A and C vote
   for her and B signs again. Bo learns Shirley in step 11.
2. **Forget one promise.** A and C report no vote for ballot two.
   A forgets the promise and votes for Steve in ballot one. D votes
   for Steve too. Ada gets ABD. The cashier still has the blank pages
   ABC. A and C can vote for Shirley in ballot two. Bo gets ABC in
   step 12.

These are shortest paths in the two faulty graphs. The search compares
whole states and stops at 200,000 states per graph. Hitting that limit
means the search is incomplete. Each proof of the same permission has
the same effect on disk. Keep one such proof. Repeated deliveries that
change nothing need no step. There are no queues, timers, retries or
other crashes. The search checks safety in this small model.

### What would the signatures tell Ada?

Play the [same two schedules][replay] on the C voters. Use the test
keys from the Moon drawing. Predict which receipts will pass the
verifier when A comes back with last week's disk.

```sh
cmake -S tests -B build/receipt -DQUORUMKIT_BUILD_BPCON=ON
cmake --build build/receipt --target bpcon_replay
./build/receipt/bpcon_replay
```

```text
Repeated B: rejected. Both receipts say Steve.
Latest disk: only Shirley.
Old disk: Steve and Shirley.
```

The first schedule stops at the permission with B's page twice. The
cashier tries again with ACD and recovers Steve. Deliver the old receipt
after the new one. Both still pass.

The second schedule reaches A with an instruction for ballot one.
A's latest disk says two. A refuses. D votes for Steve. B and D alone
cannot settle the drawing. A and C go on to vote for Shirley in two.

Now break just the store. Give A the earlier image it really wrote.
A votes for Steve in one. A's signed page for two is still in flight.
That page says A never voted. Ada can get three votes for Steve and Bo
can get three for Shirley. Both receipts pass. The host broke the rule
that protects an honest voter's memory. Leave A offline if the store
cannot establish which image is current.

[A second observer][observer] knows B can lie. It rebuilds each image
and signed message from the calls, checks each Ed25519 signature and
keeps every honest vote across saves. It spots A's lower ballot at the
save and the two possible winners before C sends the last vote. Try
hiding a save from the observer, passing off approvals as votes,
repeating a signer or changing a signature. Each check fails.

These are three scripted runs with two names and two ballots. The
search above counts the states in the symbolic model.

[replay]: https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/byzantine/replay.cpp
[observer]: https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/byzantine/history.hpp
[race]: https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/byzantine/drawing.cpp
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
