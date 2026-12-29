---
sidebar_label: Fast Paxos
description: Ask whether D and E could have settled a Fast Paxos drawing before the new coordinator took over.
---

# Fast Paxos

Fast Paxos lets clients send proposals straight to voters. Skipping
the trip through a coordinator saves time when clients rarely compete
for the same decision. If votes split, a coordinator can start a new
round to find out which proposals could have won.

## What did D and E hear first?

The annual report goes to press at noon. Alice has sent *Steve* to all
five desks for the cover caption. Bob has sent *Shirley*. Each desk
saves the first name it hears after the coordinator opens a fast round.

The coordinator loses power before anyone gets a receipt. The next
coordinator asks for promises. Only three desks answer.

- A voted for Steve.
- B voted for Shirley.
- C promised to sit out the old round. C never voted in it.

D and E haven't answered. Suppose three votes could settle the
drawing. Which caption can go to press?

## Try both stories

Give D and E to Alice. Now ADE have chosen Steve. Rewind and give D
and E to Bob. Now BDE have chosen Shirley. The new coordinator saw exactly
the same answers both times.

Try requiring four votes to settle a fast round. Then change C's
answer to Steve. Predict which names could have won each time.
Run [the drawing][drawing] from the root of the checkout.

```sh
lake build QuorumKit.Paxos.History.Fast.Reachable HistoryTests.FastDrawing
lake env lean --run lean/examples/paxos/Fast.lean
```

```text
Need 3, C: no vote, valid=false, Steve=true, Shirley=true
Reject the prepare
Need 4, C: no vote, valid=true, Steve=false, Shirley=false
Choose a fresh proposal
Need 4, C: Steve, valid=true, Steve=true, Shirley=false
Propose Steve
```

`valid` checks the voting rules. [The example][drawing] tries the
first rule on purpose. It asks which names are possible even when
the rule is unsafe. In the last line, ACDE might have chosen Steve.
The coordinator has to propose Steve. Alice still needs to hear
that enough desks voted for that proposal.

## Count the missing votes

Start with one drawing, a fixed group and honest voters. Each vote
survives a crash. The new coordinator gets one genuine answer from each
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

- `P + C > N`. A new coordinator hears from every winning classic quorum.
- `P + 2F > 2N`. Two fast quorums share at least `2F - N` names.
  A new coordinator hears from someone in that overlap.

[Try every ordered pair of fast quorums][tests] and every prepare of
three on five voters. Three fast votes leave 180 of 1,000 triples with
no shared name. Four leave zero of 250.

<span id="what-can-the-next-cashier-propose" />

## What can the next coordinator propose?

Give the coordinator two consecutive rounds. Odd rounds are fast. Even
rounds are classic. Save the number with each vote so the same vote
keeps its kind after a restart. The example runs a full prepare for
classic round two. It uses [Figure 2 of Fast Paxos][fast].

1. Check every answer. Reject the wrong round, a repeated voter or a
   name outside the group. A reported vote must come from a lower round.
2. Find the highest round with a vote. An empty drawing leaves a free
   choice. If all the votes at the top name Steve, propose Steve.
3. A split at the top can happen in a fast round. Try the missing-voter
   test on each name at the top. Propose the one that passes. If no
   name passes, choose any proposal.

Now suppose C reports *Gale* from classic round two. A and B still
report their split from round one. What should a prepare in round three
do? It has to protect Gale. Each classic coordinator can pick just one
name in its round. Try [the other cases][tests], including a pair of
conflicting classic votes that must stop recovery.

`Quorums.recover` returns a restriction on the coordinator. A free
choice lets it pick a proposed name. In a fast round it can also let
each applicant propose directly. Only matching votes in one round count
toward a decision. `Quorums.learned` checks four votes in round one
and three in round two in this drawing.

## Race the two rounds

Can D vote for Steve after the new coordinator has heard from ABC? Try it
in [the five-voter model][model]. From the root of the checkout run:

```sh
./test.sh
.lake/build/smoke-cmake/paxos_fast
```

Start right after a fast invitation. Lose every reply to the applicants.
Each voter can save either name once. A classic prepare can interrupt
at any point. One step saves a promise and reports that voter's last
vote. Freeze the first three answers. Try both proposals for
recovery. Any three voters can then save the classic proposal. D can
still vote in the fast round until D promises or votes in the new round.

The checker tries all nine pairs of missing reports before each proposal.
Then it counts actual saves in each round, including votes that a later
save erased. With four votes to win the fast round, the search visits
85,878 states and takes 243,555 steps between them. It reaches 30,600
terminal states at depths up to 12 with zero cutoffs.

Now break one rule at a time. The search prints a shortest path to
two winners in each graph:

- Allow three fast votes. A reports Steve. B and C report Shirley.
  D votes for Shirley. Counting both missing voters for Steve would
  give Steve three. The coordinator picks Steve and ABC save it. Bob had
  already won with BCD. This takes 11 steps.
- Forget to count the missing voters. ABCD choose Steve. ABE report
  Steve, Steve, Shirley. The coordinator sees no four matching answers and
  lets Bob pick Shirley. ABC save Shirley in step 12.

Each edge costs one step. The search stops at the third classic vote.
It covers one slot, two names, a fast round and a classic round. It
tries all sets of three responders, including sets that leave out the
coordinator. It combines each save and report into one event. There
are no queues, timers, retries, duplicates or crashes in this model.
Each run has room for 200,000 states. Hitting that limit makes the
search incomplete.

## Follow the proof

In [the quorum proof][quorums], `triple` finds the shared voter.
`possible_of_choice` keeps a winner when everyone in the overlap
reports the winning vote. `witness` finds an answer backing two possible
votes. `unique` concludes they're the same vote. `fast_pair` also finds
a common voter in any two fast quorums when nobody starts recovery.

[Follow a winning name][proof] through `Drawing.forces`. Take any
later prepare. One winner has to answer. Its reply carries the winning
vote or a higher vote. Look at the highest round in all the replies.

- At the winning round, every winner who answered still reports that
  vote. A fast winner passes the missing-voter test. [The selection
  proof][pick] finds it even if the first reply carried another name.
- Above the winning round, ask which prepare allowed each of those
  high votes. Each such prepare took place in a smaller round than the
  one we're checking. Apply the same argument there. Every high vote
  must name the winner.

`Drawing.free` rules out an earlier choice when the coordinator gets
a free hand. `Drawing.agreement` covers any two choices for this one
drawing, including two in the same fast round.

## Pull the plug on the coordinator

[Replay this drawing in Lean][replay]. A saves its promise for round
one, collects promises from ABC and sends an invitation to all five
voters. Then A crashes. Can it send a different invitation in round one
when it comes back?

The [step model][steps] gives A one chance to send. A uses it up when
it sends the invitation. A restart clears any pending prepare. The
promise on disk stops A from starting the same round twice.

Let the old invitation arrive after the restart. B hears Shirley first.
ACDE vote for Steve. Drop every acknowledgment. B restarts too. Try
sending Steve to B in round one. Its disk still says Shirley.

A owns rounds one and two, B owns three and four, and so on around the
group. A can now prepare classic round two. ABC report their votes. A
wants Shirley and [the prepare forces Steve][invitation]. When ABC vote
in round two, A and C replace the votes that helped Alice win round one.
The proof tracks both decisions.

[`Run.drawing`][reachable] builds the agreement premises from these
kinds of events. Each invitation has a prepare behind it. Every saved
vote follows one invitation. `Run.validity` traces a chosen name back
to a proposal, even across several recoveries.

The model uses the [ordinary acceptor](./index.md) at one slot. It
assumes honest voters, authenticated messages, fixed membership and a
single owner of each durable disk. It allows lost, delayed and repeated
messages. The proof covers safety. This example recovers with a full
classic prepare. Progress needs a stable coordinator, working disks and
enough replies for that prepare and a classic decision.

[Try the power cut in Java](../java/fast.md). Change one vote and
predict what A will hear when it opens the store again.

<span id="ask-the-cashier-in-c" />

## Ask the coordinator in C

What happens if A and C both voted for Steve and used different
buffers? [The C caller][caller] passes the whole name in each reply.
[Lean][binding] compares the bytes. Link `QuorumKit::FastPaxosC` and
include [`quorumkit/paxos/fast.h`][header]. Try the same drawing:

```sh
./test.sh
.lake/build/smoke-cmake/fast_paxos_c
```

The program tries 243 ways to fill five disks with Steve, Shirley or
no vote. Hide two voters and try both proposals. In 440 of the
4,860 recoveries four disks already agree. Every one of those
recoveries must pick that name.

Use one group of 1 to 64 voters. The host checks the group identity,
authenticates each sender and keeps one writer on each disk. Commands
can hold 0 to 1,024 bytes, including zero bytes inside a name.

1. Find the next round with `quorumkit_paxos_fast_next_round`. Pass
   the highest round you know, including the promise on disk. A zero
   result after a successful call means you ran out of rounds of that
   kind. See [`next_round`][lookup] for the owner and round checks.
2. Use `quorumkit_paxos_fast_prepare` at the coordinator first, then
   at the other voters. Save each promise before sending it.
3. Call `quorumkit_paxos_fast_invite` once with the first complete
   prepare. A successful call can give you a pointer to the fresh
   command or to one of the replies. [Check the lookup][lookup].
   Copy the command before releasing those buffers. A null pointer
   opens the round to direct proposals. An empty command has a pointer
   and a length of zero.
4. Each voter checks `quorumkit_paxos_fast_cast` with the invitation
   for this round and the command it heard. Save a successful vote
   before answering. A restart needs both the promise and the vote.
5. Use `quorumkit_paxos_fast_learned` with one mask per round and
   command. Repeated replies set the same bit. Never add a vote for
   Shirley to Steve's mask.

In the first round, ACDE set bits 0, 2, 3 and 4 for Steve. That gives
`1 + 4 + 8 + 16 = 29`. B sets bit 1 for Shirley. [`Fast.learned_mask`][lookup]
shows that checking Steve's mask gives the same answer as counting
his votes in the full reports. [Try the split][replay] with
`lake build HistoryTests.FastDrawing`.

## Cut power at the last voter in C++

Link `QuorumKit::FastPaxos` and include
[`quorumkit/paxos/fast/drawing.hpp`][peer]. Run [the drawing][case] with
`.lake/build/smoke-cmake/fast_paxos_cpp`. Look at `LastVote`. This
time one disk write decides which caption reaches the press.

Give each voter its own [store](./takeover.md). Open A with
`Drawing::Create({"book", 0, {5, 3, 3, 4}}, store)`. Give B through E
numbers 1 through 4. Use `Drawing::Reopen` to restart a voter from
the latest complete image. Drive each voter on one thread. Deliver
its outgoing packets with `Receive(sender, bytes)` after authenticating
the sender. Check `ready` on every step.

1. Call `OpenFast()` on A. A saves a promise and prepares round one.
   ABC answer. A sends an open invitation. At each voter,
   `GetStatus().open` now reads 1.
2. Send each applicant's proposal straight to each voter for this drawing.
   At A, C and D deliver `Propose(1, "Steve")` first. At B deliver
   `Propose(1, "Shirley")` first. Each voter saves its first name
   and tells every other voter. Lose all those packets.
3. Deliver Steve to E. Cut power during the save. Reopen E. Have B
   call `Recover("Shirley")` and collect promises from B, E and A in
   classic round four. Which name must B propose?

If the write made it to disk, E reports Steve. A and E plus the two
missing voters could have chosen Steve. They did. If the old image
survived, E reports no vote. Neither name could have won. B is free
to pick Shirley. ABE can now choose that name in round four.

`Retry()` starts a new round of the same kind while the coordinator
waits for promises. After issuing an invitation it repeats the exact
invitation. Any voter can repeat its saved vote. An applicant can repeat
a proposal if it arrived before the invitation. A restart forgets pending
prepares and invitations. Use a fresh classic prepare if the fast round
stalls or the coordinator loses its invitation.

[Disk images and packets][records] carry the group name, quorum counts,
peer and a checksum. Give each drawing a unique name of 1 to 255 bytes.
`FastDisk1` stores a promise and at most one vote. `Fast1` carries one
message. Allow 2,048 bytes for either record. Each voter keeps the latest
report from each peer in memory. Learning releases slot one once per
handle. A restart can learn it again. Save the request number and receipt
in the application before answering the applicant.

<span id="can-a-separate-reader-find-the-sale" />

## Can the checker find the hidden votes?

Run `.lake/build/smoke-cmake/paxos_fast_replay` after `./test.sh`.
[The checker][observer] reads the bytes at each save. It checks the
promise, command and sender on the wire. Lose every report of a fast
vote and stop all five peers. Reopen just three. The first becomes the
coordinator. Duplicate the second voter's promise. Can the coordinator
issue a name before hearing from the third voter?

The run tries the same 4,860 cases as the C example. It delivers all
direct proposals for a case before starting recovery. Each voter that
answered reported the same thing it would have reported if the missing
two had voted later. The search above also tries those later saves.
The driver always includes the coordinator's own promise.

The checker tries all nine ways to fill in the two missing reports. It
predicts the command before recovery starts. It checks both rounds from
the saves, including the fast votes since replaced on disk. All 440
hidden decisions survive. Try `Controls` in the same file. It moves a
reply ahead of a save, puts an old disk back, prints a receipt too soon
and tries to print two different captions. Each fails a different check.

[observer]: https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/paxos/fast_replay.cpp
[drawing]: https://github.com/bringhurst/quorumkit/blob/master/lean/examples/paxos/Fast.lean
[peer]: https://github.com/bringhurst/quorumkit/blob/master/api/cpp/include/quorumkit/paxos/fast/drawing.hpp
[case]: https://github.com/bringhurst/quorumkit/blob/master/tests/cpp/paxos/fast/drawing.cpp
[records]: https://github.com/bringhurst/quorumkit/blob/master/api/cpp/src/paxos/fast/records.cpp
[caller]: https://github.com/bringhurst/quorumkit/blob/master/tests/c/paxos/fast.c
[header]: https://github.com/bringhurst/quorumkit/blob/master/api/c/include/quorumkit/paxos/fast.h
[binding]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/Native/Fast.lean
[lookup]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/History/Fast/Native.lean
[replay]: https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/FastDrawing.lean
[steps]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/History/Fast/Steps.lean
[invitation]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/History/Fast/Invitation.lean
[reachable]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/History/Fast/Reachable.lean
[rules]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/Fast.lean
[model]: https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/paxos/fast.cpp
[quorums]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/History/Fast/Quorum.lean
[pick]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/History/Fast/Selection.lean
[proof]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/History/Fast.lean
[tests]: https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/Fast.lean
[fast]: https://www.microsoft.com/en-us/research/wp-content/uploads/2016/02/tr-2005-112.pdf
[flex]: https://arxiv.org/abs/2008.02671
