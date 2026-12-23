---
sidebar_label: Elections
---

# One term, two presidents?

A, B, and C hold an election in term 8. A wins. C wins too.

```text
A's votes: A B
C's votes:   B C
```

B has some explaining to do.

## Give B an alibi

B voted for A, crashed, and forgot. Then it voted for C.

One way to fix this is to ask B to write its vote down. Where would
you put the write?

```text
send yes → crash → write A      two presidents
write A  → crash → send yes     one rather disappointed A
```

In the second case, a surviving vote ties B to A. If the write didn't
survive, no grant went out. That's why the term **and** vote must come
back as either the old pair or the new pair. A failed write stops B.
[VoteStorage.lean][vote-storage] calls the argument `deliverVote_refines`.

## Unfortunately, it is now term 12

We found two old replies in the network. B's disk only tells us who
it voted for in term 12. Can we still settle the argument about term 8?

Yes. Keep a [ledger of grants][grants] in the proof history.
[VoteHistory.lean][vote-history] ties each queued yes to a durable vote.
A new term can replace the pair on disk without erasing its history.
Replaying a reply can't invent a second choice. The candidate's own vote
counts too. A pre-vote makes no durable promise.

`one_candidate_per_vote` gets us one choice per voter per term.
[Two majorities][quorum] share a voter. Put the two facts together and
we get [election safety][election-safety]. Sorry, C.

## Follow a ballot in Lean

- [Vote][vote] and [Election][election] implement Raft §5.2 and §5.4.1.
  Compare the last log term first, then the last index.
- [CampaignWrite][campaign-write] starts from disk voters and a synced
  self vote. [VoteFlights][vote-flights] consumes a request ticket once.
- [ReplicaBallot][replica-ballot] counts the grant for that candidate
  and term. The host must pair the reply with the right request.
- [StepFacts][step-facts] lets the proof follow the candidate's tip at
  campaign start and the voter's tip at delivery. Those can be very
  different moments.

Try the same argument after [replacing B](./changing-voters.md).

[vote-storage]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Runtime/VoteStorage.lean
[grants]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Model/Grants.lean
[vote-history]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Model/VoteHistory.lean
[quorum]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Quorum.lean
[election-safety]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/ElectionSafety.lean
[vote]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Vote.lean
[election]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Election.lean
[campaign-write]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Runtime/CampaignWrite.lean
[vote-flights]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Runtime/VoteFlights.lean
[replica-ballot]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Runtime/ReplicaBallot.lean
[step-facts]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Model/StepFacts.lean
