---
sidebar_label: Commit and leader completeness
---

# The late majority

A leads term 7. A writes a command at index 12. B writes it too and
sends a successful reply. Put that reply in a drawer.

B and C elect B in term 8. A hasn't heard about the election.

Open the drawer. A counts B's reply and records a commit at 12.

Did B need a time machine to get the committed entry **before** A decided
to commit it?

## Put the events in the right order

```text
B's disk:  write A's entry → vote in term 8
A's desk:  send the entry  → ................ → open drawer
```

B couldn't accept a term 7 append after voting in term 8. The order
of the **writes** is what matters. The envelopes can take their time.

[An acknowledgment][acknowledgment] proves the follower had the prefix
through the end of that request when it accepted it. An empty heartbeat
confirms through the previous index. [DurableMatches][durable-matches]
traces each positive match to that write. [AppendFlights][append-flights]
keeps the proof through reordered replies by pairing each with its own
ticket. A new driver ignores old tickets. The host owns that pairing.

## What if C won instead?

The write majority and election majority share B. Would B have voted
for C? In the same last term, a shorter log loses. A newer tip has to
come from an intervening leader. Apply the argument in increasing term
order: every intervening winner already has the prefix. Matching appends
can't erase it before B votes.

This is [leader completeness][leader-completeness], Raft §5.4.3.
`commit_prefixes_comparable` follows: two commits agree through the
shorter one. The model here has fixed voters.

## A trap in the arithmetic

Take match indexes `[12, 12, 9]`. Can the leader commit 12 by counting?
**Check the term at 12 first.** Figure 8 in the Raft paper explains why
counting copies of an old-term entry can go wrong.

[Leader commit][commit] finds the highest quorum-backed index from the
leader's current term. Earlier entries commit along with it.
[Cluster commit][cluster-commit] proves the quorum wrote that exact
prefix. A follower learns commit through an append only as far as that
request covers. On restart it may have to [learn it again](./crash-cuts.md).

[acknowledgment]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Replication/Acknowledgment.lean
[durable-matches]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/DurableMatches.lean
[append-flights]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Runtime/AppendFlights.lean
[leader-completeness]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/LeaderCompleteness.lean
[commit]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Commit.lean
[cluster-commit]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Commit.lean
