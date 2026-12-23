---
sidebar_label: Changing voters
---

# Replace all three computers. Find the shared voter.

```text
old voters: A B C
new voters:             X Y Z
```

I'll wait.

There isn't one. Our lovely [election argument](./elections.md) needs
two majorities to share a voter. Now we've got two majorities that
couldn't share a voter if they tried.

## Sneak a third configuration in the middle

| Log says | One possible quorum |
| --- | --- |
| Old | A B |
| Joint | B C **and** X Y |
| New | Y Z |

Old and joint share B. Joint and new share Y. Every adjacent pair needs
a majority of a common list. Two out of six plus two friends on the
wrong side won't do. Try `A B C X` in the middle row. Four out of six,
and still one vote short on the new side.

[Membership.lean][membership] makes the leader drain its log before
writing a change. First [catch up the learners](../reference/replication.md#add-a-voter).
Commit the joint entry under both majorities before writing the final
list. A later leader can finish an interrupted joint change.

## Did we just assume the hard part?

Yes! What if one computer is two pages behind? Each voter campaigns
with the latest configuration on **its own** disk. A winner keeps the
ballot it won with and uses its latest log configuration for commit.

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

## Read it in Lean

Import `QuorumKit.ClusterHistory.Runtime.ChangingVoters`. The namespace
is `QuorumKit.ClusterHistory.Changing`.

| File | Evidence to follow |
| --- | --- |
| [Model][changing-voters] | A ballot's disk voters, self vote, and grant ledger |
| [Votes][votes] | <span id="trace-a-vote-to-the-logs-it-compared">The two logs compared for a vote</span> |
| [Replication][replication] | <span id="trace-a-match-index-to-a-follower-write">The accepted append behind a match score</span> |
| [Writes][writes] | <span id="trace-a-log-entry-to-its-writer">The original write behind a copied entry</span> |
| [Commit][voter-commit] | <span id="find-a-majority-for-a-committed-prefix">The majority that wrote the chosen prefix</span> |
| [Safety][safety] | <span id="prove-election-safety-and-leader-completeness-together">`Reached.safe_history` proves one winner per term, unique writes, and leader completeness together.</span> |

<span id="follow-apply-and-snapshot-recovery">This history includes replay, failed writes, crash, and reopen.</span>
[Recovering voter lists](./voter-recovery.md) and [installing images](./snapshots.md)
need their own arguments.

<span id="order-client-writes-and-reads">What can we tell a client?</span>
[Follow a read after a change](./fresh-reads.md#even-after-the-voters-change).

[membership]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Membership.lean
[changing-voters]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Runtime/ChangingVoters/Model.lean
[votes]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Runtime/ChangingVoters/Votes.lean
[replication]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Runtime/ChangingVoters/Replication.lean
[writes]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Runtime/ChangingVoters/Writes.lean
[voter-commit]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Runtime/ChangingVoters/Commit.lean
[safety]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Runtime/ChangingVoters/Safety.lean
