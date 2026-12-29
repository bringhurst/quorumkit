---
sidebar_label: 'Hilbert-Paxos: A thought experiment'
description: Try a Hilbert curve on a spiking neural network. When can a Multi-Paxos leader propose an empty tick?
---

# Hilbert-Paxos

The Registry's research office has been asked to predict when a goose
will leave the ferry. So far the office has one neuron.

**Hilbert-Paxos is a thought experiment.** Give [Multi-Paxos](../paxos.md#who-goes-first)
one slot per tick of a spiking neural network. Can a Hilbert curve keep
similar inputs close together in storage? Try the next two ticks on paper.

## Can we put spikes in Hilbert order?

A spike arrives for tick 45. The inbox for tick 44 is empty. All three
replicas are ready to vote for silence at 44. Should we let them?

## Give each axon an axis

Start with one neuron and three incoming axons, A, B and C. Each axon
can deliver at most one spike per tick. Write `100` for a spike on A
and `101` for spikes on A and C in the same tick.

That gives us a cube. Each corner describes one tick's input. With one
bit per axis, we can walk the corners in Hilbert order using a Gray code.
Follow the numbers from 0 to 7. Which bit changes at each step?

```text
Position    0    1    2    3    4    5    6    7
Axons     000  001  011  010  110  111  101  100
```

A adds 2 to the neuron's voltage. B adds 1. C subtracts 1. Start at
zero. Add up each tick's inputs. If the voltage reaches 2 or more,
the neuron fires and resets to zero. It can go below zero.

Here's the missing packet. A has a spike for tick 44. The one we
already had for tick 45 came from C. What happens if we sort the two
inputs by their positions on the curve?

| Order | First step | Second step | Spikes out |
| --- | --- | --- | ---: |
| Tick order | A takes us to 2. Fire and reset. | C takes us to −1. | 1 |
| Curve order | C at position 1 takes us to −1. | A at position 7 takes us to 1. | 0 |

Try putting both spikes at tick 44. `101` adds 1. How many spikes
would we invent by checking the threshold after A alone?

## Where does the walk save work?

Fill in the change in voltage for all eight corners. Going from `001`
to `011` turns B on. Add 1 to the previous answer. Going from `011`
to `010` turns C off. What do you subtract?

```text
Axons     000  001  011  010  110  111  101  100
Change      0   −1    0    1    3    2    1    2
```

Subtract C's weight, −1. Each step takes one addition or subtraction.
Store the answer under the three input bits. At run time the replica
can look up each tick's change directly and apply it in tick order.

Give the neuron 1,024 axons. Split them into 128 bundles of eight.
Each bundle needs 256 entries. Add the 128 answers before checking the
threshold. Now change one weight. Half the entries in that bundle need
updating. If only two axons fired, how much work would it take to add
their weights directly?

## Put the curve in the log

Lay out sixteen patches of neurons on a sheet. This time the two axes
are the row and column of a patch. Number the patches along a Hilbert
curve.

```text
 0 ──  1    14 ── 15
       │     │
 3 ──  2    13 ── 12
 │                 │
 4     7 ──  8    11
 │     │     │     │
 5 ──  6     9 ── 10
```

Once we have all the inputs for tick 44, propose one batch for slot 44.
Pack the input bits for patch 0 first, then patch 1 and so on through
15. Replicas apply the chosen batches in slot order. A new leader
follows the usual [Paxos recovery rule](../logs.md#multi-paxos-while-preparing-the-next-ballot).

To try the layout with [QuorumKit's Raft driver](../../reference/library.md#when-can-i-tell-the-client),
pass the tick number and the whole batch to `Submit` as one command.

What lets us visit patch 1 before patch 14? Each patch reads its own
state and the inputs for this tick. It writes its own next state. Every
spike it sends takes at least one tick to arrive. Try walking the sheet
backwards. Every neuron should fire at exactly the same ticks.

Cut the sheet into quarters. Each quarter occupies four consecutive
positions in the batch. A worker can pick up the whole top right corner
by reading positions 12 through 15. Which patch sits just to the left
of 14?

## Can patch 14 close tick 44?

Patch 1 is right next door. Put our neuron in patch 14. It gets C
from patch 1 and A from patch 13. Leave B disconnected.

Give each patch its own Multi-Paxos log. After applying the chosen
inputs for a tick, each patch sends its neighbors the spikes it fired.
Send an empty batch for a quiet tick. Tag each batch with the sender
and tick so a retry counts once.

Patch 14 has every batch from both neighbors through tick 40. Add each
axon's delay to the first tick we're missing from its sender.

| Sender | First tick still missing | Delay | First tick it could affect |
| --- | ---: | ---: | ---: |
| Patch 1 (C) | 41 | 5 | 46 |
| Patch 13 (A) | 41 | 3 | 44 |

Patch 1 sent C's spike at 40. It's already waiting for us at 45.
Patch 13 sent A's spike at 41. That's the packet I held back at the
start. All three voters at patch 14 are missing it.

The leader can propose inputs for ticks below **both** sums. That gets
us through tick 43. Deliver patch 13's empty batch for 42. Which number
in the table changes?

None. We're still missing 41. Deliver it twice. Now the first gap for
patch 13 is 43. Both sums come to 46, so we can finish tick 45.
Trace the two ticks again. You should get one spike at 44 and a voltage
of −1 after 45, just as you did with one log.

The empty inbox told us nothing about tick 41 at patch 13. Try the
same question with [an empty tray at the printer](../termination.md).
