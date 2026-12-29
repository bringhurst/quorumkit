---
slug: /explanation/changing-voters
sidebar_label: Changing voters
---

# Replace all three computers. Find the shared voter.

The National Goose Registry is replacing all three computers on Friday.
The circular names the old voters, the new voters and the precise
instant at which each office must change lists:

> On receipt of this circular.

```text
old voters: A B C
new voters:             X Y Z
```

Leave two envelopes in the mail room. A and B can elect A while X and
Y elect X. Our [election argument](./elections.md) depended on finding a
voter who must have voted twice. Can you find one?

## Sneak a third configuration in the middle

Give the new machines their copies first. Then, for a while, require
every decision to pass **two** tests: a majority of the old list and
a majority of the new one. That's a joint configuration. Pick a quorum
from each row and see who has to show up twice.

| Log says | One possible quorum |
| --- | --- |
| Old | A B |
| Joint | B C **and** X Y |
| New | Y Z |

Old and joint share B. Joint and new share Y. Every adjacent pair needs
a majority of a common list. Try `A B C X` in the middle row. Four
out of six, and still one vote short on the new side.

How do we get everyone to visit the middle row? Put the lists in the
log. [Membership.lean][membership] makes the leader wait for outstanding
entries to commit before writing a change. The new machines [catch up
as learners](../reference/replication.md#add-a-voter). The leader then
commits the joint entry under both majorities before writing the final
list. A later leader can finish an interrupted joint change.

## Did we just assume the hard part?

Yes! We compared neighboring rows. What if one computer is two rows
behind? Each candidate campaigns with the latest configuration on
**its own** disk. A winner keeps the ballot it won with and uses its
latest log configuration for commit. We need to know which two lists
to compare before we go hunting for a shared voter.

<span id="find-the-shared-voter-across-configurations">Take the first later winner missing a committed prefix.</span> Look at the
longest prefix its log shares with the writer. A configuration entry on
only one side needed the preceding log to drain. Those earlier commits
constrain the other side too. `VotersFromCommit.common_side` and
`CommitChoice.common_side_for_later_win` find the common majority side
for this comparison. They never require A and Z to have met.

Find the voter who both wrote the prefix and granted the vote. Follow
the writes on that voter until the grant. The candidate's log comparison
forces the missing prefix into the winner's starting log. So much for
our counterexample.

<span id="can-bo-still-add-d" />

## Can Bob still add D?

Try a smaller move. Bob [reads the voters](../reference/reads.md#who-can-vote-now)
and gets approval to add D. While he's at lunch, Alice adds X and takes
it out again. A leads the whole time. Does the approval still count?

| What Bob sees | Term | Configuration index | Voters |
| --- | --- | --- | --- |
| Before lunch | 7 | 19 | A B C |
| After lunch | 7 | 23 | A B C |

Each trip through the joint list took two entries. Bob's approval was
for 19. The leader refuses it at 23. Even a snapshot that covers the
four entries leaves the index too high for Bob's request.

Follow `unchanged_since_read` in [Admission.lean][admission]. In one
leader's log, any later voter entry has an index past the prefix Bob
read. The owner checks the group and passes Lean the index from disk.
`change_ready` checks the term, index and voter list. The owner reserves
the change in that same event. `change_reserved` rules out a second
change during catch-up. `change_joint` shows how the log takes over
at the joint write.

[Run the race][race] with a single voter and a learner, then try
[adding a fourth voter](../reference/replication.md#add-a-voter).

## Can we afford another failure?

C is down. We'd like to [move its vote to D](../java/placement.md).
A and B can still commit a correction. What happens if B loses
power just as D catches up?

| Voters | Votes needed | Available with C down | Can we lose B too? |
| --- | --- | --- | --- |
| A B C | 2 | A B | No |
| A B C D | 3 | A B D | No |
| A B D | 2 | A B D | Yes |

Adding D takes the first two rows through joint consensus. Removing C
takes the last two. Check both rows at each change. If the Registry needs
to survive one more failure throughout the move, wait for C to come back.

Try `quorumkit_raft_can_lose` in [C][c-check] or `ConfigurationView::CanLose`
in [C++][example]. To use voter names, run the same move in
[Java](../java/fleet.md#what-if-b-loses-power-too),
[Python](./python.md#can-we-lose-b-too) or [Rust](./rust.md#can-we-lose-b-too).

Pass the peers you expect to be available and the number of further
failures to try. Zero asks whether the peers on hand could form a
quorum now. The check sends no packets and grants no votes.

[`native_can_lose`][margin] proves that the check passes exactly when
the lists are valid and every outage up to that size leaves a quorum.
Each failed peer costs at most one vote per list. To see the worst
case for a list, take its first few available voters offline. The
survivors still need to communicate and cast their votes.

## Read it in Lean

Import `QuorumKit.Raft.History.Membership.ChangingVoters`. The namespace
is `QuorumKit.Raft.History.Changing`.

| File | What to follow |
| --- | --- |
| [Ballots][ballots] | The voters on disk and the candidate's self vote |
| [Model][changing-voters] | The events a replica can process and the grants they record |
| [Votes][votes] | <span id="trace-a-vote-to-the-logs-it-compared">The two logs compared for a vote</span> |
| [Replication][replication] | <span id="trace-a-match-index-to-a-follower-write">The accepted append behind a match score</span> |
| [Writes][writes] | <span id="trace-a-log-entry-to-its-writer">The original write behind a copied entry</span> |
| [Commit][voter-commit] | <span id="find-a-majority-for-a-committed-prefix">The majority that wrote the chosen prefix</span> |
| [Winners][winners] | The log each voter compared with the winner's log |
| [Safety][safety] | <span id="prove-election-safety-and-leader-completeness-together">`Reached.safe_history` proves one winner per term, unique writes, and leader completeness together.</span> |

<span id="order-client-writes-and-reads">What can we tell a client?</span>
We'll use that common voter again to [check a read after a change](./fresh-reads.md#even-after-the-voters-change).
First there's a loose end in the argument about disks.

<span id="follow-apply-and-snapshot-recovery">This history includes replay, failed writes, crash, and reopen.</span>
We know how to [recover the voters from an image](./snapshots.md). If
the power fails as we write the joint entry, [which list will we find
beside it](./voter-recovery.md)?

[admission]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Membership/Admission.lean
[margin]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Membership/QuorumMargin.lean
[example]: https://github.com/bringhurst/quorumkit/blob/master/tests/cpp/raft/election_smoke.cpp
[c-check]: https://github.com/bringhurst/quorumkit/blob/master/tests/c/raft/vote_smoke.c
[race]: https://github.com/bringhurst/quorumkit/blob/master/tests/cpp/raft/driver_guard_smoke.cpp
[membership]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/Membership.lean
[ballots]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Membership/ChangingVoters/Ballots.lean
[changing-voters]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Membership/ChangingVoters/Model.lean
[votes]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Membership/ChangingVoters/Votes.lean
[replication]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Membership/ChangingVoters/Replication.lean
[writes]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Membership/ChangingVoters/Writes.lean
[voter-commit]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Membership/ChangingVoters/Commit.lean
[winners]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Membership/ChangingVoters/Winners.lean
[safety]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Membership/ChangingVoters/Safety.lean
