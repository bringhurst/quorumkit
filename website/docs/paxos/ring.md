---
sidebar_label: Ring Paxos
description: Follow three voters and two relays through a save, a crash and a late decision in Lean, C and C++.
---

# Ring Paxos

Ring Paxos spreads the work of sending proposals across the group.
Use it when sending a copy to every voter would overload the leader's
network link. In QuorumKit's unicast example, voters pass one proposal
along a path. Each saves its vote before forwarding. The last voter
announces the decision.

## Who told C about Steve?

The cover drawing uses five desks. The north office A votes for
*Steve* and sends the name to the front desk B. The lights go out
just as B saves its vote. Its packet for the ferry office C never
leaves the building.

A can still reach C. Can it take a shortcut? Draw in the missing hop
before you decide.

```text
A → B → C → D → E → A → B
  votes     announcement
```

Count the votes C would see. A can show its own vote. C could add one
more. That leaves two votes. The drawing needs three. What would C
have to hear from B?

## Try both deliveries

Run [the drawing][drawing] from the repository root:

```sh
lake build HistoryTests.Ring
```

Look for `afterCrash`. A owns ballot 1. Each of the three voters has
saved the path with its promise. A checks their replies in voting order
and picks Steve with the [usual rule](./index.md). Only after saving
Steve can A send the first packet.

| Who sends? | Who receives? | Votes in the packet | What happens next? |
| --- | --- | --- | --- |
| A | B | A | B saves Steve. |
| A | C | A | C expects B. |
| A | C | A, B | The list looks right. The sender is wrong. |
| B | C | A, B | C saves Steve and can announce the decision. |
| C | D | A, B, C | D learns Steve and tells E. |

The [rule][rule] checks the group, ballot owner, path, slot, sender
and voting positions. Try giving B the first packet twice. Both replies
list A and B. Change the second name to Shirley and the saved vote
stops B from accepting it.

The last voter, C, starts the announcement. D and E carry it back to A
and B. They add no votes. All five desks still belong to the group.
A future ballot can put D and E on the voting path.

## Try the same packet in C

Link `QuorumKit::RingPaxosC` and include [`quorumkit/paxos/ring.h`][header].
Run [the C drawing][native] and look for the two sends from A:

```sh
cmake -S tests -B build/drawing
cmake --build build/drawing --target ring_paxos_c
ctest --test-dir build/drawing -V -R '^ring_paxos_c$'
```

`first` names ballot 1 and the path A, B, C, D, E. The group has five
members, so the first three positions vote. Pass each prepare to
`quorumkit_paxos_ring_prepare`. Save the route and promise together.
Give `quorumkit_paxos_ring_select` the three replies in voting order.
It returns source 5, the row for a fresh name. A picks Steve.

A starts with `QUORUMKIT_PAXOS_RING_LOCAL` and an empty list. For every
later hop, pass the authenticated sender to `quorumkit_paxos_ring_advance`.
On success, save Steve, append your own number and ask
`quorumkit_paxos_ring_complete` if you can announce. C can. Check each
trip back with `quorumkit_paxos_ring_notice`. A late announcement from C
still travels on the path for ballot 1.

The host checks the group on disks and packets. It owns the bytes and
compares the incoming name with the saved one. [The binding proof][comparison]
shows that passing the result of this comparison gives the same vote
as passing both names. The rules leave storage, delivery and retry timing
to the caller.

## Restart B in C++

What can A send after B loses power? Run [the C++ drawing][peer-test]
from the repository root:

```sh
cmake -S tests -B build/drawing
cmake --build build/drawing --target ring_paxos_cpp ring_paxos_records
ctest --test-dir build/drawing -V -R '^ring_paxos_'
```

Start at `Shortcut`. A prepares the path and counts one reply each from
A, B and C. C answers twice before B answers. How many votes can A send
at that point? None. Once B answers, A can save its vote and send the
name to B. Stop B after its save and restart A too. A's `Retry()` sends
exactly the original packet. B checks the full name and the pinned path
on disk. B sends the same two votes to C without another write.

Now run through `ThirdVote` twice. D takes over with the path D, E, C
and suggests *Shirley*. Only C can tell D about the first ballot.

| What survived at C? | What can D send? |
| --- | --- |
| A promise alone | Shirley. D, E and C reported no votes. |
| A vote for Steve | Steve. The vote survived even though C lost the announcement. |

In `LateRefusal`, B turns down A's prepare for ballot 1. B has
promised 14 to D. By the time the reply arrives, A has started
ballot 6. Can A still finish? On the path A, B, C it needs a fresh
prepare. A skips 11 and starts 16. Try `DifferentPath` to see A, C
and E finish ballot 6 without B.

`RelayTakesOver` gives A a different clue. A passes on the decision
from ballot 5. Check A's disk. Its promise is still zero. A remembers
5 in memory and starts its next prepare at 6. A restart restores the
promise on disk.

`PowerCut` stops the drawing before and after each of the three promises
and three votes. The failed call throws. Reopen the last complete disk.
A saved vote can outlive the call that tried to send it.

### Drive one peer

Link `QuorumKit::RingPaxos` and include
[`quorumkit/paxos/ring/unicast.hpp`][peer]. Start a new drawing with
`Unicast::Create({"book", 0, 5}, store)` at A. Give the other peers
numbers 1 through 4 and a store each. The [store contract](./takeover.md)
requires atomic publication and one writer per disk.

1. Call `Propose({0, 1, 2, 3, 4}, "Steve")` at A. A saves the path
   and sends prepares directly to B and C. The first three positions
   must vote. The rest relay the decision.
2. Send each packet in `outgoing` to its `to` peer. Call `Receive`
   with the authenticated sender and bytes. Follow `route` and `passed`
   in each step. Only a complete voting prefix can start the announcement.
3. Apply each decision in `ready`. Match its command to the applicant's
   request before printing a receipt. Each handle releases slot one once.
   `Unicast::Reopen` restores the promise and vote. Start its learner
   empty. Keep receipts across restarts for any outside effects.
4. On a timeout, call `Retry()` at the coordinator. Missing promises
   need a fresh ballot. After saving a vote the coordinator can repeat
   the voting trip. A broken path needs another `Propose` on a working
   path. Keep the same group.

Use 1 to 64 peers. A group name takes 1 to 255 bytes and a command
can take up to 1,024 bytes. `RingDisk1` and `Ring1` each fit in 2 KiB.
A packet carries the full name on the voting and decision trips. Its
checksum catches accidental damage. The transport authenticates the
sender. Keep the ring's disks and packets separate from direct Paxos.

## Can an old packet finish a new trip?

Try the cover drawing with three desks. A starts ballot 1 on ABC with Steve.
C starts ballot 3 on CBA with Shirley. B ends both voting trips. B can
receive a vote from A after promising to vote on C's path. What should
B do with it?

Run [the small model][cuts] and [the same three failures][replay] on
the C++ peer:

```sh
cmake --build build/drawing --target paxos_ring paxos_ring_replay
./build/drawing/paxos_ring
./build/drawing/paxos_ring_replay
```

The first program explores **1,957 states and 5,495 transitions**.
It reaches 195 terminal states at a maximum depth of 14 with no cutoffs.
Each coordinator starts once. Each path carries a prepare, a promise, a
vote, an announcement and a relay back to its coordinator. Deliver any
packet next. Allow one drop, one duplicate and one restart before or
after any save. At most three packets can be in flight. There are no
timers, retries or rejection replies. Every ballot has its own path.

Try breaking one rule at a time:

| Change | First failure |
| --- | --- |
| A sends before saving. | Cut power at A before its vote. B announces with only one save in four events. |
| B counts A's packet on C's path. | Restart B after it promises C. B announces with no vote from C in six events. |
| C ignores B's report. | B saves Steve and loses the announcement. C and B then choose Shirley in eight events. |

The second program delivers those inputs to the real peer. A failed
save at A gives the host no packet to send. B drops the old vote after
reopening on C's path. C recovers Steve even after a lost announcement.
An observer reads the disks and packets separately. Hide B's last save
from it. The observer can still find B's first vote. That vote belongs
to ballot 1. It cannot back the decision in ballot 3.

## Follow the saves

How can C know A voted? C only heard from B. Start with the
[events][steps] that could have produced B's send. A had to save the
first vote. B had to receive A's packet and save the same vote. Each
hop adds one name and one matching vote on disk.

[The proof][proof] follows that argument by induction. `Run.sound`
maps each event to an ordinary Paxos step. For each possible send,
`Backed.saved` finds the matching vote at every earlier position,
including the sender. Each name occurs once. The proof keeps earlier
saves even when later ballots replace the votes on disk.

`Run.chosen` shows that C's complete prefix gives a choice in that
execution. `Notice.chosen` follows the decision through the relays.
The ordinary agreement theorem now applies to two choices, even when
they used different paths.

## What if B never comes back?

A can try A, D and E at ballot 6. A saves its new promise and route,
asks D and E for promises and checks the latest vote in the replies.
In the example A reports Steve. The next proposal has to carry Steve.
A delayed packet from ballot 1 cannot contribute a vote to ballot 6.
`Run.one_route` shows why the coordinator needs a new ballot to change
the path.

This is a Lean model of one slot with a fixed group and a majority in
both phases. It starts at the coordinator and carries the full name on
every hop. [Ring Paxos][paper], §§4.3–4.4, Algorithm 3 also covers the
proposal trip to the coordinator and when to stop sending the value.
The model needs honest voters, authenticated neighbors and one durable
disk per voter. A dishonest B could invent A's vote. The proof uses no
clock. Finishing the drawing needs a working path and enough time for
its messages to arrive.

[Run both paths in Java](../java/ring.md). Stop the front desk one line
earlier. Can the ferry office get Shirley onto the cover?

[cuts]: https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/paxos/ring.cpp
[replay]: https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/paxos/ring_replay.cpp
[peer]: https://github.com/bringhurst/quorumkit/blob/master/api/cpp/include/quorumkit/paxos/ring/unicast.hpp
[peer-test]: https://github.com/bringhurst/quorumkit/blob/master/tests/cpp/paxos/ring/unicast.cpp
[header]: https://github.com/bringhurst/quorumkit/blob/master/api/c/include/quorumkit/paxos/ring.h
[native]: https://github.com/bringhurst/quorumkit/blob/master/tests/c/paxos/ring.c
[comparison]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/History/Ring/Native.lean
[drawing]: https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/Ring.lean
[rule]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/Ring.lean
[steps]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/History/Ring/Steps.lean
[proof]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/History/Ring.lean
[paper]: https://arxiv.org/abs/1401.6015
