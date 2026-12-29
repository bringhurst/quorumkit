---
sidebar_label: Raft, Paxos, VR and Zab
description: Compare when a new Raft leader, Multi-Paxos proposer, Viewstamped Replication primary or Zab primary must learn Alice's correction.
---

# Who remembers entry 7?

Alice has a receipt for the correction to file 1042. The north office
and the front desk, A and B, both saved *Steve* at position 7. A
committed the change and lost power after sending the receipt. The
ferry office, C, still lists the inspector, Dave, as a goose. Its log
ends at 6.

Bob now wants to put *Shirley* in the same box at position 8.
His receipt must tell him which name he replaced. Can C take over?
When does it have to learn about Steve?

Try the same crash under four protocols. Assume three honest replicas
and a working link between B and C. You can run the [Raft election](../raft/first-vote.md)
and a [Paxos takeover](../paxos/log.md) in QuorumKit. For Viewstamped
Replication and Zab recovery, follow the papers. The runnable Zab
example starts after synchronization.

## Four ways to take over

### Raft: before winning the election

In [Raft, §§5.3–5.4][raft], C asks B for a vote. B compares the last
term in each log, then the last index if the terms tie. Here C's log is
an older prefix of B's. B says no. C can't win with its own vote.

B can win, repair C's log and commit an entry from its own term. Even
if B missed the news that entry 7 committed, committing that later entry
covers 7 too. Try [counting copies of an older entry](../raft/commit.md)
to see why the term check matters.

### Multi-Paxos: while preparing the next ballot

In [Multi-Paxos][multi], C can lead a higher ballot. It asks a quorum,
here B and C, for promises and their accepted proposals. For **each
slot** it must carry forward the value with the highest accepted ballot
reported for that slot. B reports its vote for Steve in slot 7.

We can run several slots at once. Imagine C accepted 8 but never saw 7.
C can learn that 8 was chosen and still have to wait before it can tell
Bob that he replaced Steve. The program needs the prefix through 8. A new
leader can fill a hole with a no-op only after establishing that it's
free to choose there.

### Viewstamped Replication: while installing a view

In [Viewstamped Replication Revisited, §4.2][vr], the view number
determines whose turn it is to lead. Suppose it's C's turn. C collects
view-change messages from a majority, including itself. Each reports a
log, the last view in which the sender ran normally, an operation number
and a commit number.

C picks the log from the latest normal view, breaking ties by the
largest operation number. In our example B and C last ran in the same
view, so B's log wins. C also takes the largest reported commit number.

Read §4.3 before trying the paper's diskless design. A recovering replica
must get back up to date before it participates again. Pulling the plug
on every volatile copy at once would lose the log.

### Zab: before generating the next batch of changes

In [Zab, §IV][zab], C can be the *prospective* primary. It discovers
histories from a quorum and establishes a new epoch. The paper selects a
history by the follower's current epoch, then its last transaction ID
(`zxid`). C synchronizes the selected history with a quorum before it
starts broadcasting new changes.

A `zxid` pairs an epoch with a counter. The counter can run ahead of the
last acknowledgement. Why bother with a synchronization phase?

## The printer

Suppose A sends the printer two updates:

1. Insert page 7 in the annual report.
2. Put *Steve* at the top of page 7.

A printer that receives only the second update ruins somebody else's
page. With **primary order**, delivering the second update from A also
requires delivering the first one, in order. When both A's and C's
updates survive, those from the earlier primary come first.

There's a rule for C, too. Before C generates an update, C must have
delivered the earlier primaries' updates that will be delivered anywhere.
The [Zab paper, §III][zab] calls this **primary integrity**. Otherwise
every printer could agree on precisely the same wrong page.

[Run the printer in Lean](../zab/index.md). Give B both changes,
then hand it the second commit first. What can it print?

The [ZooKeeper service][zk] adds a client contract on top. It orders a
client's requests and provides linearizable writes. An ordinary local
read can be stale. When comparing systems, ask about the read path as
well as the broadcast protocol. QuorumKit's [fresh quorum read](../reference/reads.md)
is a separate operation for the same reason.

## Can we put the computers in a line?

In [chain replication][chain], send the update to the head. Each server
passes it down the chain. The tail answers queries and confirms updates.
A client can read from one server because of the job that particular
server does. Try reading from the head while an update is halfway down.

Now unplug the tail. Who appoints a new one? The paper gives that job
to a master, itself replicated using Paxos. Two protocols can appear in
one system at different levels.

## Can we charge for a berth we cannot reserve? {#two-tills}

Bob needs an inspection berth and a receipt for the fee. The ferry
and the accounts office keep separate replicated logs. Accounts can
reach a majority. So can the ferry. The ferry has no berths left.

**Atomic commit** requires every participant to be prepared before the
transaction can commit. In classic two-phase commit, accounts can save
its yes and then get stuck waiting for the coordinator's decision.
[Stop the coordinator](../storage/decision.md) after it tells just one
office. What can the other office learn from its own disk?

[Gray and Lamport's Paxos Commit][commit] runs a consensus instance for
each participant's outcome. All must choose *Prepared* for the transaction
to commit. A quorum can preserve the ferry's refusal. It cannot free a
berth.

[Spanner, §2.1][spanner] illustrates another arrangement: two-phase
commit across groups that each use Paxos for replication.

## Where is the voter list?

The ferry is due in dry dock. Replace C with D. After a crash, where
can the front desk find the new list?

[Raft's joint consensus](../raft/changing-voters.md) puts the
configuration in the log. [MongoRaftReconfig][mongo] keeps a separate
versioned configuration. The word *logless* in that paper refers to
membership. The corrections still go in a log. In [the proof][mongo-proof],
look for the link between the two kinds of state that prevents an old
configuration from taking over again.

## What survived the restart? {#follow-the-evidence-into-lean}

In the QuorumKit model, look at [the messages and the history][model]
side by side. The proof can look back at a record of who won an
election. A restarted voter can only use what survived and what it
learns next. Try that distinction on each of the four takeovers above.

- [What does a majority prove?][quorum] Look for `majorities_intersect`.
- [What does Raft do with it?][commit-rule] Look for `leaderCommit` and
  the test on the entry's term.
- [What reaches the application?][apply] Compare the applied prefix with
  the committed history, including replay after a crash.

For a side-by-side treatment of ballot and log recovery, see
[*On the Parallels between Paxos and Raft*][parallels]. Or move just
[one part of Paxos](./paxos.md) and see what else has to change.

[raft]: https://raft.github.io/raft.pdf
[multi]: https://www.cs.cornell.edu/courses/cs7412/2011sp/paxos.pdf
[vr]: https://www.cs.princeton.edu/courses/archive/fall19/cos418/papers/vr-revisited.pdf
[zab]: https://www.cs.cornell.edu/courses/cs6452/2012sp/papers/zab-ieee.pdf
[zk]: https://www.usenix.org/legacy/events/atc10/tech/full_papers/Hunt.pdf
[chain]: https://www.usenix.org/legacy/events/osdi04/tech/full_papers/renesse/renesse.pdf
[commit]: https://arxiv.org/abs/cs/0408036
[spanner]: https://www.usenix.org/system/files/conference/osdi12/osdi12-final-16.pdf
[mongo]: https://arxiv.org/abs/2102.11960
[mongo-proof]: https://arxiv.org/abs/2109.11987
[model]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Model.lean
[quorum]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Foundation/Majority.lean
[commit-rule]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/Commit.lean
[apply]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Application/StateMachineSafety.lean
[parallels]: https://arxiv.org/abs/1905.10786
