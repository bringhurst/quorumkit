---
slug: /explanation/log-matching
sidebar_label: Log matching
---

# Can you compare a gigabyte with two integers?

The front desk (B) helped the north office (A) win term 8. That tells
us the front desk liked the candidate's log well enough to vote for it.
Did both offices already have all the same corrections?

Here are the terms in their logs after A writes its opening no-op at
index 5. Read down a column to compare the terms for one log entry.

```text
index       1  2  3  4  5
A (leader)  1  3  3  6  8
B           1  3  3  4  4
```

B actually had a **longer** log at the election. Its last entry came
from term 4. A's came from term 6. Since the vote compares terms first,
B could vote for A.

Now A wants to send B entries 4 and 5. It says “just before these, you
should have **index 3, term 3**.” B checks. Yep.

Look at the two 3s in that column. We haven't compared a single command
byte. How do we know one office hasn't registered Steve as a goose and
the other licensed him to inspect geese?

## Find the person who wrote the 3

Trace [each copy][provenance] back through the packets that carried it.
A packet can outlive its sender, so use the [log at send time][append-source].
Eventually each trail ends at a leader proposing an entry at index 3
in term 3.

Could the trails end at different leaders? We just [ruled that out](./elections.md).
Only an [elected leader][write-leadership] can propose. Could the same
leader have written that slot twice? It appends at the tip. Accepting a
conflicting edit ends its campaign, so it can't come back and fill the
same slot again in term 3.

That leaves [one original write][write-indexes], with one sequence of
entries before it. To [splice a batch into its log][merge-prefix], the
receiver checks the entry just before the batch. Follow those checks
back to index 1 and the whole prefix comes along.

That's [log matching][log-matching]. It assumes replicas follow the
protocol. An attacker who can forge packets can write any two integers.

## Try the edit

B keeps its first three entries, cuts the conflicting 4 and 5,
and appends A's replacements. Now replay **only entry 4**. Should 5
disappear this time?

It gets to stay. We cut at 4 because we found two different terms there.
This time 4 matches, and a short batch tells us nothing about 5.

[Append][append], [Log][log], and [Follower][follower] give the rule.
[Edit][edit] and [Window][window] give the storage counts.
`planAppend_map_terms` in [the log transitions][log-transitions] lets
Lean plan with terms alone. The host must pass ordered terms and apply
the edit to the actual records.

## One more pair of numbers

B has fixed its log. How much of that does A know? Until B replies,
A has only a guess. The leader keeps two numbers. `next` is where we'll
try sending and `matched` is how far the follower has confirmed.
[AppendProbe.lean](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/AppendProbe.lean)
backs up an ordinary rejected probe without crossing a match. A
[compacted follower](./snapshots.md) can suggest a probe **ahead** in
the C++ driver. Neither suggestion counts as an acknowledgment.

Let the front desk confirm through 5 and catch up through 6. Alice's
correction is next, at index 7. This time [hide the reply](./commit.md).

[provenance]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Log/Provenance.lean
[append-source]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Replication/AppendSource.lean
[write-leadership]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Log/Leadership.lean
[write-indexes]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Log/WriteIndexes.lean
[merge-prefix]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Log/MergePrefix.lean
[log-matching]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Log/LogMatching.lean
[append]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/Append.lean
[log]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/Log.lean
[follower]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/Follower.lean
[edit]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/Edit.lean
[window]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/Window.lean
[log-transitions]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Model/LogTransitions.lean
