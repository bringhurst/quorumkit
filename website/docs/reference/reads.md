---
sidebar_label: Linearizable reads
---

# The leader says it's the leader

Unplug the leader's network cable. Ask it who the leader is.

Plug your laptop into the other half of the network. Wait for an
election. Ask again.

Two answers. Zero liars. Where can we read the current value?

## Pay with a log entry

After a read arrives, call `AppendReadBarrier`. It appends a no-op. Once
a quorum commits it and the local application catches up,
`CheckReadBarrier` succeeds. The driver advances the apply position
even if the application ignores the no-op.

A barrier works during joint consensus. While a learner is still catching
up, `AppendReadBarrier` returns `operation_in_progress`. Keep driving
replication and retry once catch-up ends.

## Pay with a round trip

`BeginReadQuorum` queues ordinary replication requests. It needs stable
voters and the leader's opening no-op applied. `CheckReadQuorum` waits
for a fresh quorum and local apply without adding a log entry.

```text
queue append  →  client asks  →  successful reply    too old
client asks   →  queue append →  successful reply    can count
client asks   →  queue append →  rejection           can't count
```

A configuration change ends the round. Keep ticking and completing RPCs
while you wait, especially with the default one call in flight per peer.

For either method, batch only reads already waiting when you start. Keep
the token with that driver and batch. Check after each event. On
`resource_unavailable_try_again`, wait for another event. Set a client
deadline. Stop on term change, leadership loss, or failure. Start fresh
after retry or reopen.

**On success, read the application on the driver thread before the next
event.** That goes for all three methods.

## Leader leases

Pay with a clock guarantee. Leave `leader_lease_ms` at zero unless you
can enforce **all** of these:

- Authenticate and authorize peer traffic. Set `voter_holdoff_ms` on
  every possible voter, including future voters, before enabling leases.
  Each waits after leader contact or reopen. Keep the wait until every
  old lease expires. No mixed engines that can skip it.
- Set `leader_lease_ms` below `voter_holdoff_ms` or `Open` fails.
  Measure elapsed time across suspend. Even on the fastest voter clock,
  the wait must outlast the longest possible leader window. Allow for
  rate error and resolution. [Check the arithmetic](../explanation/leases.md).
- Apply the opening no-op and catch up locally. No voter change or
  leadership transfer can be in progress.

The leader needs a quorum of successful appends covering the committed
configuration. Age starts when the driver **queues** the request.
Waiting for the transport to send it eats into the lease too.
After the client asks, call `CheckReadLease` with fresh time and the
leader term. It advances the clock without running timers. If the lease
is unavailable, start a quorum round or append a barrier.

`ReadAppliedData` just searches the local applied log from an index
(starting at 1) for the next data entry. Compacted? `result_out_of_range`.
No data in range? Empty. It can't tell you who's leader either.
