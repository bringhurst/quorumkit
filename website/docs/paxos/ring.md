---
sidebar_label: One unicast ring
description: Follow three voters and two relays through a save, a crash and a late decision in Lean.
---

# Who told C about Steve?

Five cashiers run the Moon drawing. A, B and C vote in order. A votes
for *Steve* and sends the name to B. B saves it and loses power. A can
still reach C. Can A take a shortcut and send Steve straight to C?

```text
A → B → C → D → E → A → B
  votes     announcement
```

Count the votes C would see. A can show its own vote. C could add one
more. That leaves two votes in a shop that needs three. What would C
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
and B. They add no votes. All five cashiers still belong to the group.
A future ballot can put D and E on the voting path.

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
The model needs honest cashiers, authenticated neighbors and one durable
disk per voter. A dishonest B could invent A's vote. The proof uses no
clock. Finishing the drawing needs a working path and enough time for
its messages to arrive.

[drawing]: https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/Ring.lean
[rule]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/Ring.lean
[steps]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/History/Ring/Steps.lean
[proof]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/History/Ring.lean
[paper]: https://arxiv.org/abs/1401.6015
