---
sidebar_label: Takeover and fresh reads
---

# What if slot 2 arrives first?

The Registry has received a correction to the goose field. The new
name is the empty string. The clerk has checked. That is the entire
correction.

The file started with *Dave*. The front desk has to print the
**previous** name on the receipt. It knows the empty string won slot 2.
It has heard nothing about slot 1. What goes on the receipt?

[A drawing](./index.md) settles one question. Give each correction
its own drawing and number the results from 1. Each position in that
log is a *slot*. In [Multi-Paxos, §3][simple] one promise covers the
whole log. The proposer picks the highest reported vote **separately
for each slot**.

[Follow the printer][delivery]. It waits for slot 1. A new leader that
finds no vote there in its prepare quorum can fill the gap with a no-op.
The no-op leaves the old name alone. The empty string clears it.

Printing in sequence gives [the log proof][log] a list of chosen values
starting at slot 1. Agreement at each slot gives the same [prefix
property][prefix] as [Raft](../raft/index.md). A shorter list matches
the beginning of a longer one.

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

The receipt says **Dave**. The no-op in slot 1 left his name on file.
In the Lean example, `correct` puts Dave on the receipt as it clears
the field. Try delivering Shirley to B now. The promise for 3 rules it out.

See `LatePromise` for a restart that leaves two replies for A in flight.
One belongs to an old ballot. The other arrives after A froze its table.

Suppose B needs three pages to report its votes. Can A take B's
place while C waits for page two? C has its own promise and the first
page from B. That's two voters. `quorumkit_paxos_prepare_full` tells C
to stop adding voters. C waits for the rest of B's pages before choosing
any commands. [Drop page two](./power.md#what-if-the-last-vote-is-on-page-three)
and watch C ask for it again.

### Which packet reaches B first?

Leave A's first proposal in the network. Give C ballot 3 and send its
prepare to B. Now cut B's power once. Will the first slot hold Shirley
or a no-op? Will the second slot still run an empty command?

```sh
cmake --build build/drawing --target paxos_holes
./build/drawing/paxos_holes
```

[The search][holes] starts after A and B have chosen the empty command
in slot 2. A has heard the answer. Its two announcements, the proposal for
Shirley at B and C's prepare at B can arrive in any order. If B saves
Shirley first, A and B have chosen that name. B must tell C about that vote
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

Look at `CheckReceipts` in that test. The file ends up blank in both
runs. If B saved Shirley first, which name did slot 2 erase? The two
receipts say **Dave**, then **Shirley**.

## How fresh is the balance?

Open a fee book for certified copies. Alice has a receipt when Bob
asks for the balance. The north office A has yet to hear about the
charge. Can it answer Bob from its local copy?

Give Bob a ticket. It names the group, the current ballot and the next
unused slot. A proposes a read marker there. Wait for that exact marker
to win and apply the log through it. A hole and an empty command each
have [their own tag][entry]. Neither can finish the read.

```sh
lake build HistoryTests.ReadMarker
```

[The test][read-test] uses one voter and a name field so you can see
which command ran. The voter saves Steve in slot 1. It marks slot 2
and restarts. The new ballot is 2. The marker still belongs to ballot 1.
Can the voter use it for a new read?

Try [the C++ test][tickets], `SameStep`. Start a fresh file and read
it twice. The voter replays both markers on restart. Its next read gets
slot 3 in ballot 2. Compare the second ticket with one the fee book
could have issued:

```text
file  slot 2  ballot 1
fees  slot 2  ballot 1
```

Compare just the numbers and the fee book can release a read of the
name. That's why the driver includes the group in the ticket.

Back at the fee book, suppose Alice's receipt already covered the slot
on Bob's ticket.
Agreement says the slot already held his marker. [Follow the marker][marker]
through every takeover to its first owner. That owner must have saved it
in the ticket slot. We checked the owner's disk when Bob asked. The slot
was empty.

So Alice's entire prefix precedes Bob's marker. [The read proof][read]
allows the learner to apply more charges in the step that releases it.
Give Bob the state at the end of that step. Start a new ticket for each
call and match the whole ticket. A lost ballot can leave Bob waiting.
A local reading could still be old.

How much of this log can B [replace with a checkpoint](./checkpoint.md)?

[holes]: https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/paxos/holes.cpp
[log]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/History/Log.lean
[delivery]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/History/Delivery.lean
[entry]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/Entry.lean
[marker]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/History/Marker.lean
[read]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/History/Read.lean
[read-test]: https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/ReadMarker.lean
[tickets]: https://github.com/bringhurst/quorumkit/blob/master/tests/cpp/paxos/read.cpp
[takeover]: https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/Takeover.lean
[driver-tests]: https://github.com/bringhurst/quorumkit/blob/master/tests/cpp/paxos/driver_smoke.cpp
[prefix]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Specification/ReplicatedLog.lean
[simple]: https://lamport.azurewebsites.net/pubs/paxos-simple.pdf
