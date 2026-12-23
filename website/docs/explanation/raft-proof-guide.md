---
sidebar_label: Start with a bet
---

# Bet me I can't break Raft

I'll take three computers, a power strip, and control of the network.
You get to pick the order in which a computer writes to disk and sends
a reply. I'll try to get two different commands committed at index 7.

You can take as long as you like. So can I. In fact, I can unplug the
network and go on vacation.

That last move wins me a bet about **progress**. It gets me absolutely
nowhere on our bet about **safety**.

## Follow the protocol

| My move | Your defense |
| --- | --- |
| <span id="follow-an-election-across-a-cluster">Crash a voter between two votes</span> | [One term, two presidents?](./elections.md) |
| <span id="follow-an-append">Send the right term with the wrong command</span> | [Why compare so few bytes?](./log-matching.md) |
| <span id="follow-commit">Count copies of an old entry</span> | [The trap in the arithmetic](./commit.md#a-trap-in-the-arithmetic) |
| <span id="follow-a-committed-prefix-through-an-election">Elect a leader before the old one counts its replies</span> | [The late majority](./commit.md) |
| Cut power halfway through deleting a log | [The remains of a write](./crash-cuts.md) |
| <span id="follow-a-snapshot-install">Throw the log away on purpose</span> | [The follower that knew too much](./snapshots.md) |
| <span id="follow-a-voter-change">Replace every voter</span> | [Where did the overlap go?](./changing-voters.md) |
| Lose power while changing the voters | [Which list survives?](./voter-recovery.md) |
| <span id="follow-a-command-through-apply-and-replay">Apply a command twice</span> | [Replay after a crash](./client-history.md#build-the-execution) |
| <span id="follow-a-client-reply">Eat a client's reply</span> | [One possible history](./client-history.md) |
| <span id="order-two-observations">Read twice at the same index</span> | [Two reads, one position](./client-history.md#what-if-the-read-didnt-add-an-entry) |
| <span id="follow-a-leadership-change">Hide an election from the old leader</span> | [A suspiciously late reply](./fresh-reads.md) |
| Give a leader a very slow watch | [How long is 40 milliseconds?](./leases.md) |

## Read the cluster proofs

Open [the model][cluster-model] and [its umbrella import][cluster-history].
Start with empty logs, fixed voters, stable identities, and crash faults.
Drop, duplicate, or reorder messages. This model skips pre-votes and
denied vote replies. The proofs also keep a history. Imagine a security camera the
replicas can't see. It can tell us who wrote entry 7 after everyone has
forgotten. It can never help a replica decide how to vote.

Run `./test.sh` to recheck the declarations. Try the
[fixed-voter examples](https://github.com/bringhurst/quorumkit/blob/master/tests/cluster_history.lean)
and [changing-voter examples](https://github.com/bringhurst/quorumkit/blob/master/tests/changing_voters.lean).

## Read the local rules

Put Figure 2 of the [Raft paper][raft] next to [Replica.lean][replica].
See [the thesis][thesis] for pre-votes, transfers, and reads. The
[TLA+ model][tla] is another way to read the protocol.
A transfer asks a voter to campaign. It still needs the votes. A leader
can step down if it loses contact with a quorum. Staying in contact alone
never earns a [read lease](../reference/reads.md#leader-leases).

## End-to-end proof work

Ask which model a theorem is about. A fixed voter list, a changing
configuration, and a clock with a known error give different guarantees.
The proofs still need a connection to real file contents, syncs, C and
C++ lifetimes, peer authentication, RPC pairing, callback order, and
client responses. They don't prove a real cluster will make progress.

The power strip is still useful. [Try the tests](./testing-architecture.md).

## Verification and alternative designs

[Change one rule](./reading-list.md) and find a paper about what breaks.

[cluster-model]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Model.lean
[cluster-history]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory.lean
[raft]: https://raft.github.io/raft.pdf
[replica]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Replica.lean
[thesis]: https://web.stanford.edu/~ouster/cgi-bin/papers/OngaroPhD.pdf
[tla]: https://github.com/ongardie/raft.tla
