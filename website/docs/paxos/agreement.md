---
sidebar_label: Agreement and origin
---

# What if somebody reports a higher vote?

Alice won the last inspection berth on the ferry in [ballot 1](./index.md).
The front desk still has that page. Desk D has a later one. As the
ferry office prepares ballot 8, B reports Alice at 1 and D reports a
vote at 6.

Cover the name beside 6. Could it be Bob?

Start at [the agreement proof][agreement]. Look for `predecessor`.
Every prepare quorum includes somebody who voted for Alice at 1. Their
promise for 8 prevents them from voting at 1 afterward. Their notebook
must already have a vote at least as recent as 1.

The [disk proof][disk] establishes that fact even when later votes
replace earlier ones. The [selection proof][selection] tells us the
highest reported vote lies between 1 and 8, including 1 and excluding 8.

So where did the proposal at 6 get its name? Ask the same question
about its prepare. Each step takes us to a smaller ballot. We must end
at 1, where the only proposal was Alice. That's the induction in `preserves`.

## Who proposed Steve first?

Start a separate drawing for the annual report cover. Every proposer
claims to have copied Steve. Can they all be right?

Take the first ballot in which an owner
issued Steve. If its prepare turned up a vote, the highest vote would
have to say Steve. That vote came from an earlier ballot. We picked
the first one, so every answer had to be empty for this slot.

[`Execution.origin`][origin] shows that the first owner had to use
Steve as a fresh proposal. In a log, the owner can propose a no-op
to fill a hole. The Registry checks that a name belongs in the drawing
when it admits a fresh proposal.

Now let Alice learn the name from ballot one and Bob from ballot three.
[The one-drawing contract][one] asks for a proposal behind each
announcement, the same name for everyone and at most one announcement
per learner. [Try announcing twice][twice]. A learner needs to remember
what it already announced if that promise spans a restart.

[BPCon uses the same contract](../protocols/bpcon.md#what-can-alice-announce).
Which signatures must a learner check there?

## What if C forgets a vote?

Give A one chance to propose *Steve* in ballot 1. Give B one chance to
propose *Shirley* in ballot 2. Can both names get two votes? Try every
packet order in [the small model][ballots].

```sh
cmake -S tests -B build/drawing
cmake --build build/drawing --target paxos_ballots
./build/drawing/paxos_ballots
```

The first run visits 582,381 states and 3,642,158 transitions. It reaches
632 terminal states. The greatest distance from the start is 18 events.
There are no cutoffs and no conflicting choices in this graph.

The model starts with three empty disks, one slot and two proposers.
Each counts its own promise and vote. A save and its two sends take
one step. A receiving voter can save and answer in one step. Try a
restart just before or just after any one save. The reply disappears
in both cases. A restarted proposer loses its turn once it has started.
Old packets can still arrive. Allow one drop and one extra copy, taken
anywhere. The queue holds at most seven packets. There are no timers,
retries, rejection replies or learner broadcasts. A proposer prints
when it gets a matching second vote.

The observer remembers each saved vote, even after a higher ballot
replaces it. The second run makes a restarting voter forget its vote.
Here is a shortest failure in this graph:

1. A and B each save a local promise and send prepares.
2. C promises A. A gets the reply and votes for *Steve*.
3. C votes for *Steve* and loses power before answering. A and C have
   chosen *Steve*. C forgets the vote when it comes back.
4. C promises B. B hears about an empty slot and votes for *Shirley*.
5. A votes for *Shirley* too. Both names have won.

[The native driver test][driver-tests] loses the same reply in
`LostDecision`. The second disk keeps its vote. The new owner recovers
*Steve*. The third model run lets a voter reply before saving. Look
for a receipt after just one save. Both broken rules live in the test.

## What did we prove?

Start at `Reached.start` in [the step model][steps]. The group passes
the intersection test once. Each step records a save, freezes a table
of replies or restarts a peer. The network can repeat a saved reply,
delay it or lose it. Follow `Reached.execution` in [the proof][reachable].
It builds the premises of `Execution` in [the agreement proof][agreement].

A, B and C take turns numbering ballots. A saves a promise for 4,
sends a prepare and crashes. Can A use 4 again? A reads 4 from disk.
B owns 5 and C owns 6. [`Ballot.next`][numbering] gives A ballot 7.
Each voter compares `Ballot.owner` with the sender of the prepare.
Try the last 64-bit ballot with `lake build HistoryTests.Ballots`.

[`next_promise`][owner] shows how saving that number starts the
owner's turn in the model. Every accept traces back to a vote saved
by that owner. `Recorded.one_vote` shows that an owner can never
save a second value at that ballot and slot. The table behind the vote
consists of real promises. Two chosen values in one slot must agree.

[`valid_group`][prepare-table] checks that numbering the voters from
zero gives each one a unique name. That lets the native code check
intersection using just the three counts. `freeze_prepare` shows that
counting one row per sender gives the same quorum as looking up
each member in the table. The host has to assemble complete replies
from distinct voters for the same ballot.

Now count the votes in one slot. C sets bit 2 for its own vote. B
answers twice. Both replies set bit 1. The mask is `4 + 2 = 6`.
[`learned_mask`][mask] shows that checking those bits gives the same
answer as looking for each voter in the replies.

How does C know which command B saved? B's reply names the ballot and
slot. C looks up its own vote there. Both votes trace back to that
one proposal. [`Delivery.hear_mask`][accepted] follows the replies
from the saves to the learner's inbox. Run `lake build HistoryTests.Takeover`
to see why C still needs slot one before printing slot two.

Try [the driver's `LateAcceptance` test][driver-tests]. A needs three
votes for Steve in ballot 5. A and D have voted. B's answer arrives
for the right slot in ballot 1, when A proposed Shirley. Counting it
would give Steve a receipt with only two votes. A waits for C.

What if the disks already hold three votes? Run
[`SendBeforeSaving`][send-test] in `paxos_oracle`. Use the same four
voters. Leave D offline. A, B and C have voted for Steve. A hears
twice from B. The test knows Steve won. A needs C's reply before
announcing the result.

Now A recovers Steve in ballot 5. C's reply for ballot 1 arrives
after C has replaced its vote on disk. Only the new reply completes
ballot 5.
[Replay the sends](./takeover.md#replay-a-failure) to check each packet
against the saves and replies that preceded it.

The model assumes honest peers, authentic messages, one owner per disk
and recovery of the latest complete image. A reply from an earlier
save can arrive at any time. The C++ tests compare particular runs. The host still
has to save before sending and authenticate the sender. Printing a slot
once in a run leaves the application responsible for recognizing an
applicant's retry after a crash.

The proof needs no clock. It leaves progress open. Two impatient proposers
can keep starting higher ballots before either collects enough votes.

[Run the log in C++](./takeover.md) and cut the power before a vote gets back.
For small examples of individual rules, read [the Lean tests][tests].
For designs that change a rule, visit [the Paxos family](../protocols/paxos.md).

[origin]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/History/Consensus.lean
[one]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Specification/Consensus.lean
[twice]: https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/Consensus.lean
[numbering]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/Ballot.lean
[owner]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/History/Ballot.lean
[prepare-table]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/History/Prepare.lean
[mask]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/History/Mask.lean
[accepted]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/History/Accepted.lean
[disk]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/History/Acceptor.lean
[selection]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/History/Selection.lean
[agreement]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/History/Agreement.lean
[steps]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/History/Steps.lean
[reachable]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/History/Reachable.lean
[driver-tests]: https://github.com/bringhurst/quorumkit/blob/master/tests/cpp/paxos/driver_smoke.cpp
[send-test]: https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/paxos/oracle_test.cpp
[ballots]: https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/paxos/ballots.cpp
[tests]: https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/Paxos.lean
