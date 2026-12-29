---
sidebar_label: Faults, timing and trust
description: Compare crash faults, Byzantine agreement, asynchronous protocols, federated quorums and probabilistic finality by asking whose votes count.
---

# Can two captions win?

The printer has two receipts for the cover of the annual report.
Alice's says Steve, signed by A and B. Bob's says Shirley, signed by
B and C. Same drawing. Same round. Mallory runs desk B and both of
her signatures are genuine.

Yesterday B could crash. Today B can lie. We've changed the **fault
model**. Our [old argument about two majorities](./quorums.md) still
finds a shared voter. Unfortunately, it finds B.

## Put an honest voter in the overlap

Open a fourth desk, D. Require three of A, B, C and D to sign. Pick any two groups
of three. How many names do they share?

At least two. With at most one liar, at least one shared voter follows
the rules. In a common Byzantine fault model with `3f + 1` replicas and
at most `f` faulty ones, two sets of `2f + 1` overlap in at least
`f + 1`. We can still assemble one such set if all `f` stay silent.

## Try forgetting one vote

[Count the names in Lean][overlap]. Each authorized member has one
position on the list. A signature fills that position once, even if a
hundred copies arrive. `honest_overlap` finds a shared honest voter.
`same_round` takes one more premise. That voter signs at most one value
in this round. Which premise would a blank disk break?

```sh
lake build HistoryTests.Overlap
cmake -S tests -B build/drawing
cmake --build build/drawing --target byzantine_receipts
./build/drawing/byzantine_receipts
```

The [experiment][receipts] gives two honest applicants one drawing and
two authorized proposals. Alice collects signatures for *Steve*. Bob
collects them for *Shirley*. Each can announce their own proposal once,
as soon as they see enough distinct signatures for it. Agreement means
they never announce different winners.

B can lie from the start. Anyone can delay, omit or relay a signed
statement, even after a restart. A relay has to show the statement.
Knowing who spoke on a connection gives the next applicant no proof of
what they said. The model records which statements each member issued.
No one can add a signature in someone else's name. Repeated deliveries
have the same effect as the first. We skip steps that change nothing.

| Rule | What the search finds |
| --- | --- |
| Two signatures out of three | Four signatures and four deliveries give the two applicants different winners. |
| Three out of four, one restart from disk | All 2,241 states pass. The search visits 11,034 transitions. |
| Three out of four, one restart with a blank disk | A signs Steve, restarts and signs Shirley. B backs both names too. Both applicants can finish in 13 steps. |

The search tries every order of signing, delivery and one honest
signer's restart after voting. Each edge costs one step. The first
failure has a shortest trace in this model. In the working run a signer
saves its choice before releasing the signature. The disk survives the
restart. We assume fixed identities and no stolen keys.

This one-round experiment has no clock and no leader. Split the honest
votes and let B stay silent. Both applicants can wait forever. Progress
would need a way to bring the voters together again. What may the
shared voter sign in a **later** round? How does a new leader discover
the earlier decision? Follow [Lamport's example][byzantizing] in §3.
[Run the BPCon drawing](../bpcon/index.md) and try to replace a lost
receipt. For the proof, start by [giving the coordinator permission to pick
either name](./pcon.md).

| Paper | What to follow through a change of leader |
| --- | --- |
| [PBFT][pbft] | Follow a request through pre-prepare, prepare and commit. Watch which prepared requests a new view has to preserve. |
| [Tendermint][tendermint] | A validator prevotes and precommits. Trace the lock it carries into the next round and which later votes let it change its mind. |
| [HotStuff][hotstuff] | A quorum certificate records votes for a proposal. In the chained version, look for the certified chain that permits commitment. One certificate alone won't do. |

For storage with different trust assumptions, [Byzantine Quorum
Systems][bqs] asks what changes when a reader can check the data for
itself. For a different timing assumption, [Dolev and Strong][ds] study
authenticated broadcast in synchronous rounds. The `3f + 1` calculation
above isn't a universal price for tolerating liars.

## Will we ever pick a winner?

Let's give B an excellent reputation again. Nobody lies. I'll just
delay messages. Every time you think you're going to decide, I'll pick
the next message to deliver.

[Fischer, Lynch and Paterson][flp] show that in their fully asynchronous
model, even one possible crash is enough to defeat a deterministic
consensus algorithm's guarantee of termination. There's an admissible run
that never decides. This leaves plenty of room for algorithms that never
make conflicting decisions.

Which assumption would you change?

- **Wait for better weather.** In one model of [partial synchrony][dls],
  a bound on message delay holds after some unknown time. A protocol can
  preserve safety through a long outage and rely on a timely period for
  progress. HotStuff is one example.
- **Flip coins.** In [Ben-Or's crash protocol][benor], a process can
  make a random choice when the votes don't settle its next preference.
  With a correct majority and the paper's delivery and scheduling
  assumptions, it terminates with probability one. There's no deadline.
  Compare [Rabin's shared coin][rabin] with independent local flips.
- **Agree on a batch.** [HoneyBadgerBFT][honey] uses reliable broadcast
  and binary agreements to settle on a common subset of proposals.
  [Bracha's broadcast][bracha] is a useful smaller puzzle: if one correct
  recipient delivers a sender's message, what gets the others to deliver
  the same message? A silent faulty sender need never get a message out.
- **Build a graph first.** [Narwhal and Tusk][tusk] separate distributing
  batches from ordering them. Narwhal records references to earlier
  batches in a directed acyclic graph. Tusk uses a shared random choice
  to pick a leader block after the relevant messages have circulated.

[Failure detectors](./membership.md) give us another way to describe
what progress needs. What if we eventually all point to the same live
leader, even if we can't say when that will happen?

## Who handed out the ballots?

So far we could name all four desks. Now let anyone with an internet
connection vote. What keeps one person from voting a million
times?

| Design | Where does influence come from? | What should we check before trusting the result? |
| --- | --- | --- |
| [Stellar consensus][stellar] | Each participant chooses acceptable groups of peers, called quorum slices. A quorum contains a slice for every member. | Which participants remain in an [intact set][intact] given the actual faults and trust choices? |
| [Algorand][algo] | Participants privately determine eligibility for committees, weighted by stake. | What fraction of stake follows the rules? How likely is a bad committee? Which network assumptions does this version use? |
| [Bitcoin][bitcoin] | Proof of work gives competing histories weight. Nodes follow the valid chain with the most accumulated work. | Given the distribution of work and message delays, what risk remains after waiting for more blocks? |
| [Snowflake, Snowball and Avalanche][snow] | Repeated samples of peers reinforce a preference. | How are peers selected, how much influence can faulty peers have and when does the stopping rule allow an answer? |

Try drawing two separate households in Stellar. If everybody trusts
only their own household, each can form a quorum without the other.
Where would our honest shared witness come from?

One useful distinction: Ben-Or uses probability to answer **when will
we decide?** The Snow family also asks **how likely is disagreement?**
Which question would Alice want answered before she starts the press?

[overlap]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Foundation/Overlap.lean
[receipts]: https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/byzantine/receipts.cpp
[byzantizing]: https://lamport.azurewebsites.net/pubs/web-byzpaxos.pdf
[pbft]: https://doi.org/10.1145/571637.571640
[tendermint]: https://arxiv.org/abs/1807.04938
[hotstuff]: https://arxiv.org/abs/1803.05069
[bqs]: https://doi.org/10.1007/s004460050050
[ds]: https://doi.org/10.1137/0212045
[flp]: https://groups.csail.mit.edu/tds/papers/Lynch/jacm85.pdf
[dls]: https://groups.csail.mit.edu/tds/papers/Lynch/jacm88.pdf
[benor]: https://ying-zhang.cn/dist/1983-ben-or.pdf
[rabin]: https://doi.org/10.1109/SFCS.1983.48
[honey]: https://doi.org/10.1145/2976749.2978399
[bracha]: https://doi.org/10.1016/0890-5401(87)90054-X
[tusk]: https://arxiv.org/abs/2105.11827
[stellar]: https://www.stellar.org/papers/stellar-consensus-protocol.pdf
[intact]: https://arxiv.org/abs/1911.05145
[algo]: https://people.csail.mit.edu/nickolai/papers/gilad-algorand.pdf
[bitcoin]: https://bitcoin.org/bitcoin.pdf
[snow]: https://arxiv.org/abs/1906.08936
