---
slug: /explanation/elections
sidebar_label: Elections
---

# One term, two presidents?

Two offices have sent in their election returns. Both claim the right
to sign the Registry's next entry at index 7. Check the votes for term 8:

```text
A's votes: A B
C's votes:   B C
```

The north office (A) has a majority. So does the ferry office (C).
Whose signature appears on both forms?

## Give B an alibi

The front desk (B) says it voted for the north office, crashed and
forgot. By the time the ferry asked, the front desk had every reason
to think it still had a vote to give.

Let's make B write down its choice. Where would you put the write?
I'll put the crash right between the two operations.

```text
send yes → crash → write A      two presidents
write A  → crash → send yes     one rather disappointed A
```

In the second case, a surviving vote ties B to A. If the write didn't
survive, no grant went out. Either way I can't collect two yeses from B.

There's a detail hiding in “write A.” B has to remember **which term**
that vote belongs to. After a crash the disk must give us the old pair
or the new pair. A failed write stops B. That's the storage contract
behind `deliverVote_refines` in [VoteStorage.lean][vote-storage].
[Fail the write on B](../explanation/testing-architecture.md#run-three-crash-tests)
and watch C ask for the vote after B restarts.

## Unfortunately, it is now term 12

We found two old replies in the network. B's disk only tells us who
it voted for in term 12. Can we still settle the argument about term 8?

This is where we rewind the proof's [ledger of grants][grants].
[VoteHistory.lean][vote-history] ties each queued yes to a durable vote.
Changing the pair on disk in term 12 leaves the record of term 8 in
the ledger. Even if I deliver the same envelope twice, both copies
lead back to the same choice.

A's vote for itself goes in that ledger too. A pre-vote, the preliminary
question about whether a campaign might succeed, makes no durable promise.

`one_candidate_per_vote` gets us one choice per voter per term.
[Two majorities][quorum] share a voter. Put the two facts together and
we get [election safety][election-safety]. At most one office can win
that term.

## Follow a ballot in Lean

[Run the requests](./first-vote.md) to see what the front desk remembers.

- [Vote][vote] and [Election][election] implement Raft §5.2 and §5.4.1.
  Compare the last log term first, then the last index.
- [CampaignWrite][campaign-write] starts from disk voters and a synced
  self vote. [VoteFlights][vote-flights] consumes a request ticket once.
- [ReplicaBallot][replica-ballot] counts the grant for that candidate
  and term. The host must pair the reply with the right request.
- [StepFacts][step-facts] lets the proof follow the candidate's tip at
  campaign start and the voter's tip at delivery. Those can be very
  different moments.

We'll come back to that shared voter when we [replace B](./changing-voters.md).
For now A has won term 8. B still has an old log. How much of it can A
trust after [comparing just two integers](./log-matching.md)?

[vote-storage]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Persistence/VoteStorage.lean
[grants]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Model/Grants.lean
[vote-history]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Model/VoteHistory.lean
[quorum]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Foundation/Majority.lean
[election-safety]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Election/ElectionSafety.lean
[vote]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/Vote.lean
[election]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/Election.lean
[campaign-write]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Election/CampaignWrite.lean
[vote-flights]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Election/VoteFlights.lean
[replica-ballot]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Election/ReplicaBallot.lean
[step-facts]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Model/StepFacts.lean
