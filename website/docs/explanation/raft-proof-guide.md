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

## Pick a move

| My move | Your defense |
| --- | --- |
| Crash a voter between two votes | [One term, two presidents?](./elections.md) |
| Send the right term with the wrong command | [Why compare so few bytes?](./log-matching.md) |
| Elect a leader before the old one counts its replies | [The late majority](./commit.md) |
| Cut power halfway through deleting a log | [The remains of a write](./crash-cuts.md) |
| Throw the log away on purpose | [The follower that knew too much](./snapshots.md) |
| Replace every voter | [Where did the overlap go?](./changing-voters.md) |
| Return two different answers to the same question | [One possible history](./client-history.md) |
| Give a leader a very slow watch | [How long is 40 milliseconds?](./leases.md) |

## Read the cluster proofs

Open [the model][cluster-model] and [its umbrella import][cluster-history].
A step can change a disk, put a message in a queue, deliver it, or crash
a replica. The proofs also keep a history. Imagine a security camera the
replicas can't see. It can tell us who wrote entry 7 after everyone has
forgotten. It can never help a replica decide how to vote.

Run `./test.sh` to recheck the declarations. Try the
[fixed-voter examples](https://github.com/bringhurst/quorumkit/blob/master/tests/cluster_history.lean)
and [changing-voter examples](https://github.com/bringhurst/quorumkit/blob/master/tests/changing_voters.lean).

## Read the local rules

Put Figure 2 of the [Raft paper][raft] next to [Replica.lean][replica].
See [the thesis][thesis] for pre-votes, transfers, and reads. The
[TLA+ model][tla] is another way to read the protocol.
[More papers](./reading-list.md) change one rule at a time.

## End-to-end proof work

Ask which model a theorem is about. A fixed voter list, a changing
configuration, and a clock with a known error give different guarantees.
The proofs still need a connection to real file contents, syncs, C and
C++ lifetimes, peer authentication, RPC pairing, callback order, and
client responses. They don't prove a real cluster will make progress.

The power strip is still useful. [Try the tests](./testing-architecture.md).

[cluster-model]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Model.lean
[cluster-history]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory.lean
[raft]: https://raft.github.io/raft.pdf
[replica]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Replica.lean
[thesis]: https://web.stanford.edu/~ouster/cgi-bin/papers/OngaroPhD.pdf
[tla]: https://github.com/ongardie/raft.tla
