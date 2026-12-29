---
slug: /explanation/leases
sidebar_label: Lease arithmetic
---

# How long is 40 milliseconds?

Alice wants to check the name in file 1042. The north office has a
[reply from the ferry](./fresh-reads.md) that predates her call. Can
it use that reply to answer her without another trip across the water?

Ask every voter to make a promise. After hearing from the leader, each
will wait 80 ms before helping to elect a replacement. The leader will
trust that promise for just 40 ms.

For now we'll cheat in the same convenient way as the simulator. Give
everyone a single clock and watch one of the replies the leader needs
for a quorum.

```text
 0 ms   leader queues an append
10 ms   voter receives it and starts waiting
37 ms   leader gets the reply
40 ms   that contact expires at the leader
90 ms   voter finishes waiting
```

How much lease did the reply buy us? **Three milliseconds.** The clock
started when the driver queued the request. Even the time it spent
waiting for the network to send it came out of our 40 ms.

Try starting the stopwatch when the reply arrives instead. Now delay
the reply until 100 ms. We'd give the leader a brand-new lease on the
strength of a promise that expired 10 ms ago.

## Now steal the shared clock

Give the voter a fast watch and the leader a slow one. Whenever the
leader thinks “my window is still open,” the voter had better be
thinking “I can't vote yet.”

[Lease.lean][lease] uses this test for each voter, in common rate units:

```text
leader window × fastest voter rate + scaled clock error
    ≤ voter wait × slowest leader rate
```

Try rates of 101 and 99 with a scaled error of 100. How much of the
80 ms wait can we shave off? Surely 41 ms will do for a 40 ms lease.

```text
40 × 101 + 100 = 4140
80 ×  99       = 7920     fits
41 ×  99       = 4059     doesn't fit
```

So “41 is bigger than 40” is a lousy clock specification. Measure
elapsed time through suspend and account for resolution. Clock offsets
can differ. The rate and error assumptions have to hold in the real world.

## Why can't somebody else win?

The arithmetic buys us one waiting voter at a time.
`voter_waits_through_leader_window` says that voter's wait covers the
leader's window. A restart begins a full wait again. How does one
patient voter stop an election?

There's our old friend the shared voter. Both the contact quorum and a
competing election must require a majority of a common list.
`lease_delays_election_on_local_clocks` finds the voter who would have
to be waiting and voting at the same time. The reading leader can count
itself if it hasn't voted in a competing election.

These are timing lemmas. Follow the [driver's lease rules](../reference/reads.md#leader-leases)
for every voter or stick to a quorum round.

[lease]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/Lease.lean
