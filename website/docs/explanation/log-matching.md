---
sidebar_label: Log matching
---

# Can you compare a gigabyte with two integers?

Here are the terms in two logs. Indexes start at 1.

```text
index       1  2  3  4  5
leader      1  1  3  3  5
follower    1  1  3  4  4
```

The leader wants to send entries 4 and 5. It says “just before these,
you should have **index 3, term 3**.” The follower checks. Yep.

We haven't compared a single command byte. How do we know that the two
3s don't mean “name it Steve” and “launch Steve into orbit”?

## Find the person who wrote the 3

1. [Each copy][provenance] came from a proposal at that term and index.
   A packet can outlive its sender. Use the [log at send time][append-source].
2. Only an [elected leader][write-leadership] can propose. Only one
   leader won term 3. It appends at the tip. Accepting a conflicting edit
   ends its campaign, so it can't write that slot twice in term 3.
3. That [one original write][write-indexes] had one prefix. A matching
   previous entry connects the two prefixes. [Splicing the log][merge-prefix]
   preserves the connection.

That's [log matching][log-matching]. It assumes replicas follow the
protocol. An attacker who can forge packets can write any two integers.

## Try the edit

Here the first conflict is at 4. Keep three entries, cut the old 4 and 5,
append the new ones. Now replay **only entry 4**. Should 5 disappear?
No. A short matching batch carries no evidence against 5.

[Append][append], [Log][log], and [Follower][follower] give the rule.
[Edit][edit] and [Window][window] give the storage counts.
`planAppend_map_terms` in [the log transitions][log-transitions] lets
Lean plan with terms alone. The host must pass ordered terms and apply
the edit to the actual records.

## One more pair of numbers

`next` is where we'll try sending. `matched` is how far we know we got.
[AppendProbe.lean](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/AppendProbe.lean)
backs up an ordinary rejected probe without crossing a match. A
[compacted follower](./snapshots.md) can suggest a probe **ahead** in
the C++ driver. Neither suggestion counts as an acknowledgment.

[Now count the real replies.](./commit.md)

[provenance]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Log/Provenance.lean
[append-source]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Replication/AppendSource.lean
[write-leadership]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Log/Leadership.lean
[write-indexes]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Log/WriteIndexes.lean
[merge-prefix]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Log/MergePrefix.lean
[log-matching]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/LogMatching.lean
[append]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Append.lean
[log]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Log.lean
[follower]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Follower.lean
[edit]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Edit.lean
[window]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Window.lean
[log-transitions]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ClusterHistory/Model/LogTransitions.lean
