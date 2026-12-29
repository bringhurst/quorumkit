---
slug: /explanation/raft-proof-guide
sidebar_label: Proofs
---

# Bet me I can't break Raft

Give me three computers, a power strip and control of the network.
You get to insist that each computer follow Raft. I get to choose when
the power goes out and which packets make it through.

The National Goose Registry has six entries in its log when Alice
[corrects file 1042](./index.md). Entry 7 says Steve. Your bet is that
once that entry commits, nobody can ever commit a different command at
index 7. I'll try to put Shirley there.

My cheapest move is to unplug the network and take a month off. Imagine
the queue outside the Registry when I get back. How many conflicting
entries have the voters committed?

Zero. I've won a bet about **progress** that nobody offered me. To win
our bet about **safety**, I have to produce two committed logs that
disagree at the same position.

## Follow the protocol

New to Lean? [Spend five minutes with B](./first-vote.md) and run the
voting rule before the first election.

I'll start by trying to elect two leaders in the same term. If that
fails, I'll try two different terms. Each time you close a loophole,
we'll change one thing about the experiment and try again.

| My move | Your defense |
| --- | --- |
| <span id="follow-an-election-across-a-cluster">Crash a voter between two votes</span> | [One term, two presidents?](./elections.md) |
| <span id="follow-an-append">Send the right term with the wrong command</span> | [Why compare so few bytes?](./log-matching.md) |
| <span id="follow-a-committed-prefix-through-an-election">Elect a leader before the old one counts its replies</span> | [The late majority](./commit.md) |
| <span id="follow-commit">Count copies of an old entry</span> | [The trap in the arithmetic](./commit.md#a-trap-in-the-arithmetic) |
| Cut power halfway through deleting a log | [The remains of a write](./crash-cuts.md) |
| <span id="follow-a-snapshot-install">Throw the log away on purpose</span> | [The follower that knew too much](./snapshots.md) |
| <span id="follow-a-voter-change">Replace every voter</span> | [Where did the overlap go?](./changing-voters.md) |
| Lose power while changing the voters | [Which list survives?](./voter-recovery.md) |
| <span id="follow-a-client-reply">Eat a client's reply</span> | [One possible history](./client-history.md) |
| <span id="follow-a-command-through-apply-and-replay">Apply a command twice</span> | [Replay after a crash](./client-history.md#build-the-execution) |
| <span id="order-two-observations">Read twice at the same index</span> | [Two reads, one position](./client-history.md#what-if-the-read-didnt-add-an-entry) |
| <span id="follow-a-leadership-change">Hide an election from the old leader</span> | [A suspiciously late reply](./fresh-reads.md) |
| Give a leader a very slow watch | [How long is 40 milliseconds?](./leases.md) |

## Read the cluster proofs

If you're playing along in Lean, open [the model][cluster-model] and
[its umbrella import][cluster-history]. We start with empty logs, fixed
voters, stable identities, and crash faults. I can drop, duplicate, or
reorder messages. This model skips pre-votes and denied vote replies.

Suppose I crash every voter and wait for a new election to overwrite
the last vote on each disk. How will you check the old election? The
proof keeps a history. Think of a camera over the ballot box. We can
rewind it to see who voted in term 8. The replicas never see the film.

Run `lake build HistoryTests` to check the [examples][examples].
Pick a file and move a crash one step earlier. Which check fails first?

| File | What to try |
| --- | --- |
| `FixedVoters.lean` | Crash a voter after it sends a grant. |
| `SnapshotRecovery.lean` | Reopen with part of the old log. |
| `VoterRecovery.lean` | Lose the final voter list during a write. |
| `JointCampaign.lean` | Restart a candidate during a joint election. |
| `Handoff.lean` | Delay a reply until the new voters elect a leader. |
| `HandoffRecovery.lean` | Install a snapshot and replay the remaining commands. |

## Read the local rules

Put Figure 2 of the [Raft paper][raft] next to [Replica.lean][replica].
B is campaigning in term 8. A sends an append for term 8. B lacks the
previous entry. Will B reject the append? Will it keep campaigning?
Make both predictions before you open [the receiver][messages].
Try the same exercise with the [TLA+ model][tla].

For instance, suppose a leader asks B to take over. B now knows it
should campaign. It still needs the votes. Or suppose a leader loses
contact with a quorum. It can step down. Does staying in contact give
it permission to serve reads? That's a much stronger promise, as we'll
see with [leases](../reference/reads.md#leader-leases). [The thesis][thesis]
covers pre-votes, transfers, and reads.

## End-to-end proof work

Each of those promises has assumptions. Check which voters a theorem
allows to change and what it assumes about the clocks. Then ask what
has to happen on a real machine for one step of the model to hold.

Take a vote. Did the file contain the right term when the sync finished?
Did the C and C++ objects live long enough to return the answer? Did we
authenticate the peer, pair the RPC with its request, and run callbacks
in the right order before replying to the client? Those connections
still need checking. The proofs don't guarantee progress in a real
cluster either. Keep the power strip for [the tests](../explanation/testing-architecture.md).

## Verification and alternative designs

Once you've seen why a rule works, [try changing it](./reading-list.md).
For our first round we'll keep the rules and give B a very short memory.

[examples]: https://github.com/bringhurst/quorumkit/tree/master/tests/lean/HistoryTests
[cluster-model]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Model.lean
[cluster-history]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History.lean
[raft]: https://raft.github.io/raft.pdf
[replica]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/Replica.lean
[messages]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/Replica/Messages.lean
[thesis]: https://web.stanford.edu/~ouster/cgi-bin/papers/OngaroPhD.pdf
[tla]: https://github.com/ongardie/raft.tla
