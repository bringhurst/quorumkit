---
sidebar_label: SWIM and membership
description: Follow a missed SWIM probe through suspicion, gossip and refutation. See which systems agree on a membership view and what a Raft voter change requires.
---

# Has C left the shop?

A asks C for a heartbeat. Nothing. A tries again. Nothing.

Bo is standing in front of C watching it print receipts.

Before sending somebody upstairs to restart C, what's the cheapest
experiment we can try downstairs?

**Ask B to try.** Maybe the broken part is the link between A and C.
[Run the probe in Lean](../swim/index.md) and drop B's reply.

## Follow one SWIM probe

[SWIM][swim] splits the job in two. One part looks for failures. The
other spreads news about membership. Follow the version with the
*suspicion* extension in §4.2.

1. A picks C to probe and sends a ping. A waits for an acknowledgement.
2. The reply doesn't arrive in time. A asks a few peers, including B,
   to ping C on its behalf. B can relay C's acknowledgement back to A.
3. Suppose that fails too. A suspects C. Other peers hear about the
   suspicion in the ordinary traffic of probes and replies.
4. C hears that somebody suspects **C, incarnation 7**. It can announce
   **C, alive, incarnation 8**. An old suspicion about 7 arriving tomorrow
   can't undo that news.
5. A peer whose suspicion timer expires without a refutation can declare
   C failed. Another peer might already have heard from C.

An incarnation orders reports about **one member**. It says nothing
about whether A and B have the same list of members. The paper calls
this *weakly consistent membership*.

Now pause A's event loop for a second. When it wakes, A has missed
replies from practically everybody. Which computer would you inspect
first?

[Lifeguard][lifeguard] teaches a SWIM member to take its **own** health
into account. It adjusts probe timing, gives suspicions time to gather
independent confirmation and tries to tell a suspected member promptly.
C has a much better chance of refuting a rumor it actually hears.

## Four questions hiding in a membership list

### 1. How surprised am I by the silence?

A fixed timeout gives a yes or no. The [φ accrual failure detector][phi]
turns the observed gaps between heartbeats into a suspicion score. A
client might route the next request elsewhere at a low score and wake
a human at a higher one. The score measures how unusual the delay is
under the model. It isn't the probability that C crashed.

[Chandra and Toueg][detectors] classify detectors by **completeness**
(who eventually suspects a crashed process) and **accuracy** (which
live processes escape suspicion, and when). Try describing the guarantee
you need before choosing a timeout.

The eventual leader detector [Ω][omega] offers a particularly small
promise. Eventually all correct processes keep naming the same correct
process. Nobody gets a bell telling them when *eventually* has arrived.
A leader still needs the protocol's authority to serve a request.

### 2. Who will hear about it?

These papers tackle different parts of getting a message across a large
shop. You can study each without deciding what the message means.

| Paper | Job |
| --- | --- |
| [Epidemic algorithms][epidemic] | Compare replicas to repair differences through anti-entropy, or pass on a rumor while it's fresh. |
| [HyParView][hypar] | Keep a small active set of neighbors and a passive set of potential replacements. A node needn't know the whole group. |
| [Plumtree][plumtree] | Send the payload along a tree. Advertise it on other links so a peer that missed a branch can ask for a copy. |
| [SWIM][swim] | Give membership updates a ride on the probes and acknowledgements already going between peers. |

A hundred copies of A's suspicion still amount to one observation.

### 3. Which list do we install next?

A *view* names the group for a stretch of its life. [Rapid][rapid]
collects alerts from several observers and tries to identify a whole set
of changes together. It then uses consensus to agree on a view change.
The common case is cheap when the observers propose the same change.
Disagreement has a recovery path.

[Virtual synchrony][vs] connects changes of view with message delivery.
Ask what the members that move together from one view to the next must
have delivered in the old view. A list of addresses alone can't answer
that question.

### 4. Whose vote counts?

Split four voters down the middle. A and B can talk. C and D can talk.
Everybody times out everybody on the other side.

If each pair removes the other pair from its local voter list, how
many leaders could we get? How many receipts for the same drawing?

With the original four voters, each side has two of the three votes it
needs. Both must wait. A failure detector can prompt an operator to
**propose** a removal. Raft's [membership protocol](../raft/changing-voters.md)
decides when a changed list can count. The [Paxos family](./paxos.md#who-remembers-the-old-voters)
has other ways to carry decisions across that boundary.

Even if all four answer our next ping, we still don't know if the last
receipt has printed. [Can we turn off the shop?](./termination.md)

[swim]: https://www.cs.cornell.edu/projects/Quicksilver/public_pdfs/SWIM.pdf
[lifeguard]: https://arxiv.org/abs/1707.00788
[phi]: https://doi.org/10.1109/RELDIS.2004.1353004
[detectors]: https://doi.org/10.1145/226643.226647
[omega]: https://doi.org/10.1145/234533.234549
[epidemic]: https://doi.org/10.1145/41840.41841
[hypar]: https://doi.org/10.1109/DSN.2007.56
[plumtree]: https://www.dpss.inesc-id.pt/~ler/reports/srds07.pdf
[rapid]: https://www.usenix.org/system/files/conference/atc18/atc18-suresh.pdf
[vs]: https://doi.org/10.1145/41457.37515
