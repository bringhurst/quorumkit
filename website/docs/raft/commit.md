---
slug: /explanation/commit
sidebar_label: Commit and leader completeness
---

# The late majority

The north office (A) leads the Registry in term 8. Alice corrects file
1042 to Steve. The leader and the front desk (B) both save the change
at index 7. Put the front desk's reply in a drawer.

While it's in there, cut the line to the north office. The front desk
and the ferry office (C) elect B in term 9. A hasn't heard about the
election.

Open the drawer. A counts B's reply and records a commit at 7. Raft
says every later leader must have that entry. B won the election
**before** A counted the reply. Did B need a time machine?

## Put the events in the right order

```text
B's disk:  write A's entry → vote in term 9
A's desk:  send the entry  → ................ → open drawer
```

B couldn't accept a term 8 append after voting in term 9. The order
of the **writes** is what matters. The envelopes can take their time.

To see why the envelope is still useful, ask exactly what it proves.
[An acknowledgment][acknowledgment] says B had the prefix through the
end of that request when it accepted it. Even an empty heartbeat
confirms through the previous index.

That last detail makes the address on the envelope important. A yes to
a heartbeat at 6 won't do for Alice's correction at 7. The host pairs each
reply with its request ticket. [AppendFlights][append-flights] follows
that ticket through reordered replies and [DurableMatches][durable-matches]
traces each positive match to a write. A new driver ignores old tickets.

## What if C won instead?

Keep A isolated. Now suppose C wants to put Shirley at 7. It needs
B's vote. If C's last entry is from an earlier term than B's, B
refuses. If both end in term 8, a shorter log loses. A log just as
long or longer already contains Steve by [log matching](./log-matching.md).

What if C waits a few terms and shows up with a newer tip? Pick the
**first** later winner missing Steve. Any intervening leader that wrote
that newer tip already had Steve. Copying its entry brings Steve along,
and matching appends can't erase Steve from B before the vote. There
goes our first counterexample.

This is [leader completeness][leader-completeness], Raft §5.4.3.
In the [fixed voter model][agreement], `commit_prefixes_comparable`
tells us that one committed log is a prefix of the other. Which one?
For our bet it hardly matters. Both cover index 7. The [prefix rule][prefix]
says the entries there have to match, right down to the bytes Alice sent.

## A trap in the arithmetic

Look again at the argument about C's last term. We used the fact that
the entry at 7 **came from the term in which A counted the copies**.
Change that detail. Suppose A inherited an uncommitted entry at 7 from
an older term and only now got a second copy onto B.

A and B both have the entry at 7. This time C could have a tip from
an intervening term. B could vote for C even if C lacks that entry.
Figure 8 in the Raft paper shows how the candidate can win.

[Leader commit][commit] finds the highest quorum-backed index from the
leader's current term. Earlier entries commit along with it.
[Cluster commit][cluster-commit] proves the quorum wrote that exact
prefix. A follower learns commit through an append only as far as that
request covers. On restart it may have to [learn it again](./crash-cuts.md).

[acknowledgment]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Replication/Acknowledgment.lean
[durable-matches]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Replication/DurableMatches.lean
[append-flights]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Replication/AppendFlights.lean
[leader-completeness]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Commit/LeaderCompleteness.lean
[agreement]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Commit/CommitAgreement.lean
[prefix]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Specification/ReplicatedLog.lean
[commit]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/Commit.lean
[cluster-commit]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Commit/Quorum.lean
