---
sidebar_label: Takeover and fresh reads
---

# What if slot 2 arrives first?

[A drawing](./index.md) settles one question. Tomorrow we want to take
orders all day. Give each order a place in the log, called a *slot*. A single
promise covers every slot. The proposer picks the highest reported vote
**separately for each slot**. This is [Multi-Paxos, §3][simple].

Suppose we know the name in slot 2 and have a hole in slot 1. Our receipt
shows the previous name. What could we print? Wait for slot 1. If a new
leader finds no vote there in its prepare quorum, it can propose a no-op.
That fills the hole and leaves the sign alone.

[Follow the printer][delivery]. It can hear the answer to any slot.
It prints only the next one. That gives [the log proof][log] a consecutive
list of chosen values starting at slot 1. Agreement in each slot gives
us the same [prefix property][prefix] we use for [Raft](../raft/index.md).
A shorter list matches the beginning of a longer one.

## What survives the takeover?

```sh
lake build HistoryTests.Takeover
cmake -S tests -B build/drawing
cmake --build build/drawing --target paxos_cpp
./build/drawing/paxos_cpp
```

Compare [the proof run][takeover] with `HoleBeforeAChosenSlot` in the
[C++ test][driver-tests]. Predict what B will report in its promise for 3.

| Event | What to look for |
| --- | --- |
| A and B promise 1 | A freezes those two images. |
| A saves Shirley in slot 1 | Its accept to B stays in the network. |
| A and B save an empty command in slot 2 | A learns the command. The printer waits. |
| C and B promise 3 | B reports just slot 2. C reports no votes. |
| C fills slot 1 and adopts slot 2 | C saves both local votes before sending the batch. The model lists the votes separately. |
| B answers for slot 2 first | C still needs slot 1. Its next answer releases a no-op and then the empty command. |

Try delivering Shirley to B now. The promise for 3 rules it out. See
`LatePromise` for a restart that leaves two replies for A in flight.
One belongs to an old ballot. The other arrives after A froze its table.

Suppose B needs three pages to report its votes. Can A take B's
place while C waits for page two? C has its own promise and the first
page from B. That's two voters. `quorumkit_paxos_prepare_full` tells C
to stop adding voters. C waits for the rest of B's pages before choosing
any commands. [Drop page two](./power.md#what-if-the-last-vote-is-on-page-three)
and watch C ask for it again.

### Which packet reaches B first?

Leave A's first order in the network. Give C ballot 3 and send its
prepare to B. Now cut B's power once. Will the first slot hold Shirley
or a no-op? Will the second slot still run an empty command?

```sh
cmake --build build/drawing --target paxos_holes
./build/drawing/paxos_holes
```

[The search][holes] starts after A and B have chosen the empty command
in slot 2. A has heard the answer. Its two announcements, the order for
Shirley at B and C's prepare at B can arrive in any order. If B saves
Shirley first, A and B have chosen her. B must tell C about that vote
even if B restarts before answering either leader. If B promises ballot
3 first, C can fill the hole with a no-op.

There are three peers and two slots. C prepares and votes with B.
Each save and its sends take one step. A and C announce decisions to
both other peers. We drop the other prepare and accept requests, the
rejections and the delivery acknowledgments. There are at most eight
packets in flight, no extra copies and no timers. Restart B once between
steps, including at the start or after the last delivery. Keep every
packet in flight. Once the queue empties after the restart, C retries
both decisions at B once.

The observer keeps both sets of votes and the prefix B printed before
the restart. It checks every prefix against the choices after each
step. All three printers finish in each of the six terminal states.
The search visits 4,191 states and 15,824 transitions, reaches depth 19
and cuts off no paths.

Try the three broken rules. Printing on arrival skips slot 1 in one
step. Forgetting the first vote on restart gives Shirley and a no-op
in five steps. Treating the empty command as a hole gives two choices
in slot 2 in three steps. `RestartBehindAHole` in the [driver test][driver-tests]
tries both orders of the race and loses C's first announcements. B
recovers both slots from a retry delivered in reverse order.

## How fresh is the balance?

Ada has her receipt. Bo asks how much is left in the till. A hasn't
heard about Ada's sale. Can A give Bo the old balance?

Try a rule in [the Lean model][read-test]. When Bo asks, mark the next
unused slot in the current ballot. Give Bo a ticket with that ballot
and slot. Wait for that exact marker to win and for the till to apply
through it. A hole and an empty order each have [their own tag][entry].
Neither can finish Bo's read.

```sh
lake build HistoryTests.ReadMarker
```

Suppose Ada's receipt already covered the slot on Bo's ticket.
Agreement says that slot already held Bo's marker. [Follow the marker][marker]
back through every takeover. The owner of the original ballot must
have saved it in that slot. We checked that slot on the owner's disk
when Bo asked. It was empty.

So Ada's entire prefix comes before the marker. [The read proof][read]
allows the learner to apply more orders in the step that releases the
marker. Give Bo the state at the end of that step. The host must start
a new ticket after each invocation and match it in the same group.
A lost ballot can leave Bo waiting. A local reading could still be old.

How much of this log can B [replace with a checkpoint](./checkpoint.md)?

[holes]: https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/paxos/holes.cpp
[log]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/History/Log.lean
[delivery]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/History/Delivery.lean
[entry]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/Entry.lean
[marker]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/History/Marker.lean
[read]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/History/Read.lean
[read-test]: https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/ReadMarker.lean
[takeover]: https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/Takeover.lean
[driver-tests]: https://github.com/bringhurst/quorumkit/blob/master/tests/cpp/paxos/driver_smoke.cpp
[prefix]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Specification/ReplicatedLog.lean
[simple]: https://lamport.azurewebsites.net/pubs/paxos-simple.pdf
