---
sidebar_label: Replay a lost promise
description: Find two conflicting BPCon receipts with a small search. Replay the failure with signed votes and an old disk.
---

# What if A forgets a promise?

A signs a blank page for ballot two. Power fails. A comes back with
its old disk. A delayed instruction for ballot one arrives. Can the
morning clerk still trust that blank page?

Three matching votes settle the [cover caption](./index.md). Mallory
controls one of the four desks, B. She signs for both names. Can Alice
get three votes for Steve while Bob gets three for Shirley?

## Search for two winners

Run [the two-ballot search][race] from the [checkout root](../how-to/build-and-test.md).
It uses symbolic signatures. It links no driver code.

```sh
cmake -S tests -B build/drawing
cmake --build build/drawing --target byzantine_drawing
./build/drawing/byzantine_drawing
```

Start with three blank reports from ACD in ballot one. The coordinator can
clear Steve and Shirley. B can sign either name or both throughout the
drawing. A, C and D each have at most one approval and one vote per ballot.
The search can interleave a second prepare with any of these actions.

- A step can save an approval, a vote or a promise for ballot two.
  Signing the page goes with the save. A higher ballot closes the first
  one at that voter. A signed page stays available even after the voter
  moves on.
- Try every relay of three distinct matching approvals to a voter and
  every relay of three matching votes to an applicant. A relay takes one
  step with its delivery. Alice collects a receipt for Steve and Bob for
  Shirley. Each can finish once. Any delivery can wait or go missing.
- In ballot two, ask whether **any** set of available pages lets the
  voter approve a name. B can always help most by reporting no vote
  and an approval for that name. Check this shortcut against all 12
  combinations of B's vote and approvals, plus silence. Give each honest
  voter nine possible pages. Try all eight sets of honest respondents
  and both names. That's `9 × 9 × 9 × 8 × 2 = 11,664` comparisons.

The checker counts honest signatures on disk after every step. Two
honest votes for a name could let B complete a receipt. The search
checks for competing choices even when no applicant has seen a vote.
It visits 55,972 states, 213,280 transitions and 1,844 terminal states.
The greatest depth is 16. There are zero cutoffs.

<span id="how-soon-can-bo-win-too" />

## How soon can Bob win too?

Break one rule at a time. Keep going until both applicants have receipts:

1. **Count B twice.** C and D vote for Steve. B signs too. The next
   coordinator uses the blank pages A, B, B to clear Shirley. A and C vote
   for her and B signs again. Bob learns Shirley in step 11.
2. **Forget one promise.** A and C report no vote for ballot two.
   A forgets the promise and votes for Steve in ballot one. D votes
   for Steve too. Alice gets ABD. The coordinator still has the blank pages
   ABC. A and C can vote for Shirley in ballot two. Bob gets ABC in
   step 12.

These are shortest paths in the two faulty graphs. The search compares
whole states and stops at 200,000 states per graph. Hitting that limit
means the search is incomplete. Each proof of the same permission has
the same effect on disk. Keep one such proof. Repeated deliveries that
change nothing need no step. There are no queues, timers, retries or
other crashes. The search checks safety in this small model.

<span id="what-would-the-signatures-tell-ada" />

## What would the signatures tell Alice?

Play the [same two schedules][replay] on the [C voters](./receipt.md).
Install the OpenSSL development package, version 3.5 or later. Use the
public test keys from the cover drawing. Predict which receipts will pass the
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
coordinator tries again with ACD and recovers Steve. Deliver the old receipt
after the new one. Both still pass.

The second schedule reaches A with an instruction for ballot one.
A's latest disk says two. A refuses. D votes for Steve. B and D alone
cannot settle the drawing. A and C join B to vote for Shirley in two.

Now break just the store. Give A the earlier image it really wrote.
A votes for Steve in one. A's signed page for two is still in flight.
That page says A never voted. Alice can get three votes for Steve and Bob
can get three for Shirley. Both receipts pass. The host broke the rule
that protects an honest voter's memory. Leave A offline if the store
cannot establish which image is current.

[A second observer][observer] knows B can lie. It rebuilds each image
and signed message from the calls, checks both signatures and
keeps every honest vote across saves. It spots A's lower ballot at the
save and the two possible winners before C sends the last vote. Try
hiding a save from the observer, passing off approvals as votes,
repeating a signer or changing a signature. Each check fails.

These are three scripted runs with two names and two ballots. The
search above counts the states in the symbolic model.

[replay]: https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/byzantine/replay.cpp
[observer]: https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/byzantine/history.hpp
[race]: https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/byzantine/drawing.cpp
