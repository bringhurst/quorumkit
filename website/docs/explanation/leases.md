---
sidebar_label: Lease arithmetic
---

# How long is 40 milliseconds?

Let's give the leader a 40 ms lease and each voter an 80 ms wait.
Our simulator has a single clock, which is cheating in a particularly
convenient way.

```text
 0 ms   leader sends an append
10 ms   voter receives it and starts waiting
37 ms   leader gets the reply
40 ms   that contact expires at the leader
90 ms   voter finishes waiting
```

How much lease did the reply buy us? **Three milliseconds.** Starting
the stopwatch at reply time would reward slow networks with extra time
to serve old data. Try making the reply arrive at 100 ms.

## Now steal the shared clock

Give the voter a fast watch and the leader a slow one. At the same
instant, want the leader to think “my window is still open” only if the
voter still thinks “I can't vote yet.”

[Lease.lean][lease] uses this test for each voter, in common rate units:

```text
leader window × fastest voter rate + scaled clock error
    ≤ voter wait × slowest leader rate
```

For example, with rates 101 and 99 and a scaled error of 100:

```text
40 × 101 + 100 = 4140
80 ×  99       = 7920     fits
41 ×  99       = 4059     doesn't fit
```

So “41 is bigger than 40” is a lousy clock specification. Measure
elapsed time through suspend and account for resolution. Clock offsets
can differ. The rate and error assumptions have to hold in the real world.

## Why can't somebody else win?

`voter_waits_through_leader_window` gives the inequality teeth.
`lease_delays_election_on_local_clocks` finds a voter shared by the
contact quorum and a competing election. Both must require a majority
of a common list. That voter is still waiting. A restart begins a full
wait again. The reading leader can count itself if it hasn't voted in
a competing election.

These are timing lemmas. Follow the [driver's lease rules](../reference/reads.md#leader-leases)
for every voter or stick to a quorum round.

[lease]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Lease.lean
