---
slug: /paxos
sidebar_label: Paxos
description: Run a drawing in Lean, lose the winning receipt and trace the vote that saves the sale.
---

# Who won the drawing?

The Moon shop has one telescope left. Ada and Bo each want it. Five
cashiers, A through E, agree to hold a drawing. Each keeps a notebook.

A draws Ada. A and B both write down her name. Then the power goes out
at A, taking the only copy of the receipt with it. C wants to run the
drawing again. This time Bo's name comes out of the hat.

Can C give Bo the telescope?

Let's try a rule. The cashier running a drawing must ask four cashiers
what they remember. Two votes settle the drawing. Everyone can count
their own notebook.

## Try it in Lean

From the [repository root][repo], run:

```sh
lake build QuorumKit.Paxos QuorumKit.Paxos.History
lake env lean lean/examples/paxos/Drawing.lean
```

```text
some { ballot := 2, value := "Ada" }
```

Open [the drawing][drawing]. C asked B, C, D and E. Only B remembers
Ada. Why does that one answer carry so much weight?

B can't tell C how many other cashiers voted for Ada. Maybe B was the
only one. Maybe Ada won. C has to pick a name that works in both cases.

Now change the prepare count from four to three. C could ask C, D and E
and miss both votes. The [quorum check][quorum] rejects that rule.
[Try a few other counts](../protocols/quorums.md#one-drawing).

## Which notebook do we trust?

Give each attempt a number, called a *ballot*. A cashier can use a
ballot for one name in the drawing. Nobody else may use that number.

1. **Prepare.** Ask for a promise to refuse smaller ballots. Each
   [acceptor] saves its promise before replying. The reply includes its
   most recent vote, if it has one.
2. **Accept.** The [proposer] collects enough promises for this ballot.
   It copies the name from the highest vote in those replies. If nobody
   voted, it can use the name it drew. Each acceptor checks its promise
   and saves its vote before replying.

What if B answers twice? Keep one reply from each authenticated sender.
[The proposer][proposer] checks the whole table in `Promise.validBatch`.
A second row from B fails the check even if the other rows give C a
quorum. Each vote must come from an earlier ballot. B can vote again
before C gets the reply. See `Reached.valid_batch` in [the step proof][steps]
for why B's original reply still passes.

A quorum of saved votes for the same proposal *chooses* the winner.
A [learner] can announce the result once it sees enough matching replies.
The power can fail between those two events. That's how Ada can win
without a receipt.

This is [Classic Paxos, §2][simple]. We used [Flexible Paxos, §3][flex]
to pick the two quorum sizes. For five cashiers, try three promises and
three votes. Which rule would you use if the cashier running the drawing
lost power every few minutes?

## What if A and D share a power cord?

The shop adds a sixth cashier. Put A, B and C upstairs. Put D, E and F
downstairs. Ask either floor for promises. Let two cashiers in the same
column choose a name. That's three possible pairs: AD, BE and CF.

```text
A  B  C
D  E  F
```

Pull the plug on AD. Can B finish a sale in the current ballot? Can B
start a new ballot? Try the same questions with A and B away.

```sh
lake build QuorumKit.Paxos.Families
lake env lean --run lean/examples/paxos/Grid.lean
```

```text
Closed AD: prepare=false accept=true
Closed AB: prepare=true accept=true
Closed ABC: prepare=true accept=false
some { ballot := 2, value := "Ada" }
```

BE and CF survive the first outage. Both floors lost a cashier. The
second outage leaves DEF and CF. Losing the whole top floor leaves
one way to prepare and no way to choose a new order.

Look at [the last drawing][grid]. B and E saved Ada at ballot 1.
The cashier asks DEF at ballot 2. Only E reports Ada. What makes that
one answer enough? Every floor meets every pair. E's vote rules out
an empty slot. Try adding AB to the pairs. DEF could miss both votes.

This is the grid in [Flexible Paxos, §4.3, Figure 3b][flex] with six
cashiers. The [Lean rule][families] lists each minimal set as a mask.
A is bit zero. AD is `1 + 8`. Keep the masks in increasing order and
leave out supersets. Each phase allows 1 to 64 masks over the same 1 to
64 peers. `Families.intersect` finds a common voter in any two sets of
answers that pass their respective phases.

[Check all 64 outages][grid-tests]. The calculation asks which voting
sets survive. A sale also needs a live proposer with a prepared ballot,
working disks and delivery of the required packets. A driver that saves
its own vote needs the proposer's disk even when another pair votes.
Try named sets in Lean, C, [the C++ log](./shop.md#can-d-run-the-drawing)
or [a Java shop](../java/grid.md).

### Can two different columns choose different names?

[Replay two ballots][columns] with `lake build HistoryTests.Columns`.
A gets promises from ABC and saves Ada at ballot 1. BE chooses Ada.
Then E takes over at ballot 5. E draws Bo. Ask DEF for promises and
look at the vote E reports to itself. E has to propose Ada. Now CF
can choose Ada without either of the first two votes on its disks.

[Follow the saves][family-proof] into `Family.Run.protects`. Every
accept comes from an owner who saved the proposal. Each prepare
reports real disk images. E's promise links the second proposal to the
first choice. `Protected.preserves` follows those links back through
as many ballots as it takes. `Family.Run.agreement` shows that any
two choices for one slot in the run agree.

This proof assumes honest voters, one owner per ballot, authentic
messages, durable saves and a fixed policy. A restart leaves the last
saved image in place. The model lets the owner pick genuine promises
separately for each slot. It makes no timing or progress guarantee.

### What if E has already erased the vote?

[Run the drawing again][columns]. This time E saves Ada's receipt in a
checkpoint through slot one before answering the prepare. DEF now
reports three empty vote tables. Where can E put Bo?

E's reply closes slot one. E has to start with the saved till. The
first free slot is two. Follow [the recovery proof][family-recovery]
from `Mirrors.install` through `Mirrors.promise` to `Mirrors.issue`.
Every successful save has a matching step in the full log. Above the
greatest reported cut, the replies give exactly the votes that the
full log would show. A delayed reply carries its own cut.

The proof assumes each checkpoint came from applying a consecutive
chosen prefix. `Printed.same_cut` shows why two cashiers get the same
till at the same cut. This needs the same initial state and a
deterministic application rule at both tills.

[family-recovery]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/History/FamilyRecovery.lean

### Can we check the masks another way?

On three peers there are seven nonempty sets of voters. A prepare
table can include or skip each set. That gives 128 tables. Pair each
one with each of the 128 accept tables. How many pairs will pass?

```sh
cmake -S tests -B build/drawing
cmake --build build/drawing --target paxos_grid_c
./build/drawing/paxos_grid_c
```

```text
three doors: 129 legal pairs of 16384
six doors: prepare=15 accept=37 both=13
```

[Open the C test][grid-c]. Remove empty tables and tables with redundant
sets. Send some cashiers upstairs and the rest downstairs. Can the top
floor prepare while the bottom floor chooses an order? Reject that
policy. Try all eight splits. Compare the result with the check in
`quorumkit_paxos_families_create`.

For six cashiers the test returns to the shop's two rows and three
columns. Of 64 possible outages, 15 leave a row, 37 leave a column and
13 leave both. The [C interface][families-c] copies the tables once.
Use `quorumkit_paxos_families_prepared` to check who answered. Gather
their complete reports. `quorumkit_paxos_families_select` picks a peer
for each slot. `select_family_command` in [the lookup proof][family-lookup]
checks that copying from that peer gives the proposed command. Destroy
the handle on the same thread when the group closes.

[grid-c]: https://github.com/bringhurst/quorumkit/blob/master/tests/c/paxos/grid.c
[families-c]: https://github.com/bringhurst/quorumkit/blob/master/api/c/include/quorumkit/paxos.h
[family-lookup]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/History/Native.lean
[columns]: https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/Columns.lean
[family-proof]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/History/Families.lean
[grid]: https://github.com/bringhurst/quorumkit/blob/master/lean/examples/paxos/Grid.lean
[families]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/Families.lean
[grid-tests]: https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/Grid.lean

## What if somebody reports a higher vote?

Suppose Ada won ballot 1. B reports Ada at 1. D reports a vote from
ballot 6. We're preparing ballot 8. Can the name beside 6 be Bo?

Start at [the agreement proof][agreement]. Look for `predecessor`.
Every prepare quorum includes somebody who voted for Ada at 1. Their
promise for 8 prevents them from voting at 1 afterward. Their notebook
must already have a vote at least as recent as 1.

The [disk proof][disk] establishes that fact even when later votes
replace earlier ones. The [selection proof][selection] tells us the
highest reported vote lies between 1 and 8, including 1 and excluding 8.

So where did the proposal at 6 get its name? Ask the same question
about its prepare. Each step takes us to a smaller ballot. We must end
at 1, where the only proposal was Ada. That's the induction in `preserves`.

## Who proposed Steve first?

Suppose every cashier says, “I got Steve from an earlier vote.” Can
they all be right? Start with the first ballot in which an owner
issued Steve. If its prepare turned up a vote, the highest vote would
have to say Steve. That vote came from an earlier ballot. We picked
the first one, so every answer had to be empty for this slot.

[`Execution.origin`][origin] shows that the first owner had to use
Steve as a fresh proposal. In a log, the owner can propose a no-op
to fill a hole. A shop that allows only customer names in a drawing
must check that rule when it admits a fresh proposal.

Now let Ada learn the name from ballot one and Bo from ballot three.
[The one-drawing contract][one] asks for a proposal behind each
announcement, the same name for everyone and at most one announcement
per learner. [Try announcing twice][twice]. A learner needs to remember
what it already announced if that promise spans a restart.

[BPCon uses the same contract](../protocols/bpcon.md#what-can-ada-announce).
Which evidence does each cashier have to check?

[origin]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/History/Consensus.lean
[one]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Specification/Consensus.lean
[twice]: https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/Consensus.lean

## Keep selling names

A drawing settles one question. Tomorrow we want to take orders all day.
Give each order a numbered place in the log, called a *slot*. A single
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

[holes]: https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/paxos/holes.cpp

## What if C forgets a vote?

Give A one chance to sell *Steve* in ballot 1. Give B one chance to
sell *Shirley* in ballot 2. Can both names get two votes? Try every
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

## When can B erase a vote?

A and B choose Ada in slot 1. B writes Ada's receipt in the till and
saves the till. Now erase B's vote. C wakes up, asks B for a promise
and sees no vote in slot 1. Can C sell the telescope to Bo?

Open [the checkpoint rule][checkpoint]. B saves one more number with
the till. The **cut** is the last slot the till has applied. B reports
the cut with its promise and refuses every accept through that slot.
C needs a copy of the till through slot 1 before it can take new orders.

Run `lake build HistoryTests.Takeover`. Look at the [last few checks][takeover].
The till after slot 1 looks empty. The no-op took a slot. The empty order
in slot 2 gets a receipt. Try installing the first checkpoint after the
second. Which receipt survives?

In [the proof][checkpoint-proof], `Published` ties the saved state to a
learner's consecutive prefix. `same_cut` says two copies at one cut give
the same state. `resume` identifies the chosen orders to run between cuts.
This assumes one group, one application format and deterministic replay,
including the receipt table.

Now let B promise a higher ballot or vote in slot 2 during the transfer.
`trim.install` uses B's disk when the transfer finishes. B keeps its own
promise and every vote above the new cut. `trim.prepare` and `trim.accept`
compare the result of the next request with a disk that kept every vote.

This Lean model assumes that the whole replacement survives together.
[Try a power cut in C++](./power.md#can-bo-buy-slot-one) during that
save. See [Paxos Made Moderately Complex, §4.2][collection] for the
slot rule and [Paxos Made Live, §5.5][snapshots] for the timing of a
snapshot.

## What if the promise beats the checkpoint?

Try five peers. Let A, B and C vote for Ada. E takes over with replies
from C, D and E. Predict C's answer if the checkpoint finishes just
before C saves its promise. Now reverse those two saves.

```sh
lake build HistoryTests.Recovery
```

1. **Checkpoint first.** C reports the cut. E must catch up through
   that slot before proposing anything. C can send the till separately.
2. **Promise first.** C reports a vote. Even if the packet spends a week
   in the network, E sees the vote as it stood at the promise.

[Change the counts][recovery-test] to four promises and two votes,
then five promises and one vote. B and A take C's place. In each run,
`unsafeChoice` ignores the cut and proposes Bo in Ada's slot.

Look at `intersect` in [the recovery proof][recovery-proof]. The common
voter reports a checkpoint covering Ada's order or a vote at least as
recent as Ada's. A checkpoint through that slot already includes Ada's
order. For each higher slot, `selection` shows that E sees exactly the
votes it would have used with full notebooks.

[The takeover rule][recovery] checks E's own cut and promise too.
A higher promise ends E's turn, even if the last piece of the till
arrives a moment later. E needs a reachable source for the greatest
cut it still lacks. If a source goes away, try another copy or start a
higher ballot. Leave new orders waiting until recovery succeeds.

## What if every voter erases the vote?

Run `lake build HistoryTests.Compaction`. In [this drawing][erased],
all five voters choose Ada. B sends its next promise just before saving
the till. Everybody else saves the till first. B restarts. How many
copies of the vote can A find in its new prepare quorum?

Look at `frozen`. B's promise still carries Ada's vote. All five disks
have erased it. A's own checkpoint closes slot 1. A can offer slot 2
to Bo. The last check recovers Ada's receipt from the proof of what
happened in slot 1. Run the same story with three, four and five promises.

[The compact model][compact-events] keeps a second notebook for the
proof. Each disk save must pass the checks on the compact disk. A
proposal uses the votes above each sender's cut at the time of the
promise. The second notebook records the corresponding full history.

Follow `Run.refines` in [the proof][refinement]. A checkpoint leaves
the full notebook alone. Each promise and vote must also pass the
full notebook's rules. The proof checks that the remaining suffix and
promise match after each step. `Event.frozen` protects a promise already
in flight. `Run.prefix_agreement` applies the original log theorem to
the resulting deliveries.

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

The model assumes honest peers, authentic messages, one owner per disk
and recovery of a complete image. It allows delivery of any earlier
saved evidence. The C++ tests compare particular runs. The host still
has to save before sending and authenticate the sender. Printing a slot
once in a run leaves the application responsible for recognizing a
customer's repeated order after a crash.

The proof needs no clock. It leaves progress open. Two impatient cashiers
can keep starting higher ballots before either collects enough votes.

[Run the shop in C++](./shop.md) and cut the power before a vote gets back.
For small examples of individual rules, read [the Lean tests][tests].
For designs that change a rule, visit [the Paxos family](../protocols/paxos.md).

[repo]: https://github.com/bringhurst/quorumkit
[drawing]: https://github.com/bringhurst/quorumkit/blob/master/lean/examples/paxos/Drawing.lean
[quorum]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/Quorum.lean
[numbering]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/Ballot.lean
[owner]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/History/Ballot.lean
[prepare-table]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/History/Prepare.lean
[acceptor]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/Acceptor.lean
[proposer]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/Proposer.lean
[learner]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/Learner.lean
[disk]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/History/Acceptor.lean
[selection]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/History/Selection.lean
[agreement]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/History/Agreement.lean
[log]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/History/Log.lean
[steps]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/History/Steps.lean
[reachable]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/History/Reachable.lean
[delivery]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/History/Delivery.lean
[entry]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/Entry.lean
[marker]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/History/Marker.lean
[read]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/History/Read.lean
[read-test]: https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/ReadMarker.lean
[takeover]: https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/Takeover.lean
[driver-tests]: https://github.com/bringhurst/quorumkit/blob/master/tests/cpp/paxos/driver_smoke.cpp
[ballots]: https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/paxos/ballots.cpp
[prefix]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Specification/ReplicatedLog.lean
[tests]: https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/Paxos.lean
[checkpoint]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/Checkpoint.lean
[checkpoint-proof]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/History/Checkpoint.lean
[recovery]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/Recovery.lean
[recovery-proof]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/History/Recovery.lean
[recovery-test]: https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/Recovery.lean
[erased]: https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/Compaction.lean
[compact-events]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/History/Compaction.lean
[refinement]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Paxos/History/Refinement.lean
[collection]: https://www.cs.cornell.edu/courses/cs7412/2011sp/paxos.pdf
[snapshots]: https://research.google.com/archive/paxos_made_live.pdf
[simple]: https://lamport.azurewebsites.net/pubs/paxos-simple.pdf
[flex]: https://arxiv.org/abs/1608.06696
