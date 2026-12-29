---
sidebar_label: The Paxos family
description: Explore the Paxos variants by changing one rule about quorums, collisions, dependencies, storage, routing or reconfiguration.
---

# How many ways can we change Paxos?

Alice needs to correct file 1042. Bob needs to correct file 1043.
Both are at the ferry office in Sydney. The Registry runs the ballot
in London. Each correction has to cross the world to get started.

Would you move the coordinator? Let Alice and Bob go straight to the
voters? Give each file its own coordinator? All three ideas have papers.

Start with the [one-drawing example](./quorums.md#one-drawing). The
papers below change different parts of that story. A ring describes
where messages go. A ballot describes whose proposal a voter can accept.
A dependency describes which command has to run first. One design can
use all three.

## Who goes first?

- [Classic Paxos][simple] settles one value. [The Part-Time Parliament][parliament]
  uses a sequence of decisions to keep a ledger. In [Multi-Paxos][multi]
  one leader can prepare a ballot for many slots. Ask how a new leader
  finds proposals the old one left unfinished.
- [Mencius][mencius] rotates responsibility for successive slots among
  sites. A quiet site can skip its turn. A busy site wants to know how
  long it will wait for news of that skip.
- [WPaxos][wpaxos] moves ownership of an object. Sydney can run Phase 1
  to take over file 1042, then use nearby Phase 2 quorums until another
  site takes it back. File 1043 can stay in London.
- [Flexible Paxos][flex] changes which sets of replies count. Try
  moving a prepare quorum and an accept quorum onto different continents.
  [Where must they still meet?](./quorums.md#try-it-without-counting)

<span id="what-if-both-customers-go-first" />

## What if both applicants go first?

In [Fast Paxos][fast], a coordinator can open a fast round and let clients
send their proposals directly to acceptors. Try a drawing for the **one**
caption on the annual report. Some acceptors hear Steve first and
others hear Shirley first.

The next coordinator has a puzzle. Replies are missing. Could Steve
already have won? Could the very same replies hide a win for Shirley?

[Fast Flexible Paxos][fast-flex] pinpoints an extra requirement. In
addition to the ordinary cross-phase intersections, a recovery quorum
and **any two possible fast quorums** for the earlier fast round must
share a member across all three sets. That member could only have voted
one way in that round.

Try five acceptors. Let a recovery quorum be A, B and C. Could three
votes also suffice for a fast decision?

```text
Recovery sees    A: Steve     B: Shirley    C: no vote
Missing          D             E
```

If D and E both heard Steve first, A, D and E could have chosen Steve.
If both heard Shirley first, B, D and E could have chosen Shirley.
Every pair of these three sets intersects. Their **triple** intersection
is empty. [Try four votes in Lean](../paxos/fast.md). Then let C
vote for Steve. Can anyone still propose Shirley for Bob?

<span id="which-orders-conflict" />

## Which corrections conflict?

Go back to the two files. Alice and Bob can change the names in either
order if each receipt gives the previous name on that file.

Now charge a dollar per correction. Start the counter at zero. Print
the day's running total on each receipt. Swap the two requests again.

| Order | Alice's receipt | Bob's receipt | Final total |
| --- | ---: | ---: | ---: |
| Alice, then Bob | $1 | $2 | $2 |
| Bob, then Alice | $2 | $1 | $2 |

The till balances either way. Alice can tell who went first. When you
claim two commands commute, check the replies as well as the state.
Look for both outputs in the [Java transition](../java/first-order.md).

| Paper | What fixes the order? |
| --- | --- |
| [Generalized Paxos][general] | Histories can agree up to swaps of commuting commands. A learner can extend its history with compatible information. |
| [EPaxos][epaxos] | A replica can coordinate a command and collect dependencies. Replicas need a common rule for executing cycles in the dependency graph. |
| [Bipartisan Paxos][bpaxos] | A dependency service finds conflicts. Separate consensus instances settle the command and dependencies at each graph vertex. |
| [Atlas][atlas] | A coordinator collects conflicting commands from a quorum. How many replicas reported each dependency matters on the fast path. |
| [Caesar][caesar] | Coordinators propose timestamps. A replica can wait to find out how a conflicting proposal will be ordered before it answers. |
| [Tempo][tempo] | Sites agree on timestamps and track when it is safe to execute through a timestamp. A late command mustn't slip in ahead. |

For a useful warning about versions, read [Sutra's counterexample][sutra]
alongside the original EPaxos paper. It concerns how a particular model
and implementation carried dependency information between ballots.
When comparing proofs, write down exactly which recovery rule each
one covers.

Try swapping two spikes in the [Hilbert-Paxos experiment](./paxos/hilbert-paxos.md).
Does the neuron still fire?

## What does a voter have to be?

- [Disk Paxos][disk] lets processors communicate through shared disks.
  Each processor writes its own blocks and reads other processors' blocks
  on a quorum of disks. Count failed processors and failed disks separately.
- [Cheap Paxos][cheap] runs the service on `f + 1` main processors and
  calls on `f` auxiliaries to help reconfigure after failures. Look for
  the paper's assumption about how fast the set of working processors
  can change.
- [CASPaxos][cas] changes the object itself. Recover a state and propose
  its successor. Try finding a log slot for yesterday's rename.
- [Byzantizing Paxos by Refinement][byz] asks what a participant can
  establish when another participant can send contradictory reports.
  [Run BPCon with one liar](../bpcon/index.md). Then [count the voters
  on two receipts](./faults.md).

## Where do the packets go?

| Paper | What moves off the leader's desk? |
| --- | --- |
| [Ring Paxos][ring] | [Follow one vote around a unicast ring](../paxos/ring.md). Compare the multicast and unicast versions in the paper. |
| [PigPaxos][pig] | Rotating relays forward proposals to groups of followers and combine their replies. Count the voters behind a relay. |
| [Compartmentalized MultiPaxos][compartment] | Give proposers, forwarders, acceptors and replicas separate jobs so each group can grow independently. |
| [NOPaxos][nop] | A network that preserves order can still drop packets. Replicas must agree on how to fill gaps and handle a change of sequencer. |
| [Paxos Quorum Reads][pqr] | Clients ask replicas directly. If they find accepted work whose fate is unclear, they may have to wait for it to resolve. |

A nearby idea, [CURP][curp], lets witnesses remember commuting requests
while the primary arranges normal replication. What should a witness do
when Bob wants a running total?

## Who remembers the old voters?

Suppose tomorrow's acceptors have no disks in common with today's.
How does the next coordinator find Alice's correction?

- [Stoppable Paxos][stop] can end one sequence of decisions with a stop
  command. Start the next configuration from the result of that sequence.
- [Vertical Paxos][vertical] gives an external configuration master a
  role in choosing the acceptors for a ballot. Compare versions I and II
  to see when state transfer must finish relative to activation.
- [Matchmaker Paxos][match] asks matchmakers which configurations earlier
  rounds used. The proposer can then ask the old acceptors for their
  votes. When can the matchmakers forget an old configuration?

Compare all three with [Raft's two overlapping majorities](../raft/changing-voters.md).
If the ferry stops answering, [who can take it off the list?](./membership.md)

[simple]: https://lamport.azurewebsites.net/pubs/paxos-simple.pdf
[parliament]: https://lamport.azurewebsites.net/pubs/lamport-paxos.pdf
[multi]: https://www.cs.cornell.edu/courses/cs7412/2011sp/paxos.pdf
[mencius]: https://www.usenix.org/legacy/event/osdi08/tech/full_papers/mao/mao.pdf
[wpaxos]: https://arxiv.org/abs/1703.08905
[flex]: https://arxiv.org/abs/1608.06696
[fast]: https://www.microsoft.com/en-us/research/wp-content/uploads/2016/02/tr-2005-112.pdf
[fast-flex]: https://arxiv.org/abs/2008.02671
[general]: https://www.microsoft.com/en-us/research/wp-content/uploads/2016/02/tr-2005-33.pdf
[epaxos]: https://www.cs.cmu.edu/~dga/papers/epaxos-sosp2013.pdf
[bpaxos]: https://arxiv.org/abs/2003.00331
[atlas]: https://doi.org/10.1145/3342195.3387543
[caesar]: https://doi.org/10.1109/DSN.2017.35
[tempo]: https://arxiv.org/abs/2104.01142
[sutra]: https://arxiv.org/abs/1906.10917
[disk]: https://lamport.azurewebsites.net/pubs/disk-paxos.pdf
[cheap]: https://lamport.azurewebsites.net/pubs/web-dsn-submission.pdf
[cas]: https://arxiv.org/abs/1802.07000
[byz]: https://lamport.azurewebsites.net/pubs/web-byzpaxos.pdf
[ring]: https://arxiv.org/abs/1401.6015
[pig]: https://arxiv.org/abs/2003.07760
[compartment]: https://arxiv.org/abs/2012.15762
[nop]: https://www.usenix.org/system/files/conference/osdi16/osdi16-li.pdf
[pqr]: https://www.usenix.org/system/files/hotstorage19-paper-charapko.pdf
[curp]: https://www.usenix.org/system/files/nsdi19-park.pdf
[stop]: https://lamport.azurewebsites.net/pubs/stoppable.pdf
[vertical]: https://lamport.azurewebsites.net/pubs/vertical-paxos.pdf
[match]: https://arxiv.org/abs/2007.09468
