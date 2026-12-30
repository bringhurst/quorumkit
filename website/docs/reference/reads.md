---
sidebar_label: Linearizable reads
---

# The leader says it's the leader

The National Goose Registry has two leaders on the phone. One says
Steve is on the cover of the annual report. The other says Shirley.
Both are reading the name straight off the screen.

Here's how to get those answers. Let the north office (A) commit Steve
for Alice. Pull its network cable and pause its event loop. While the
screen is frozen, B and C elect B. Bob gets his change to Shirley
committed through the new leader.

Check `GetView` on each leader before the north office takes another
tick. Each points to itself. Which one can answer a read that started
**after** the leader confirmed Bob's write?

Here are three ways to keep the old leader from answering Steve.
In each case, once the check succeeds, **read the application on the
driver thread before the next event**.

## Pay with a log entry

What if we put the question in line behind the edits? When it arrives, call
`AppendReadBarrier`. It appends a no-op. Even if A writes one on its
own disk, it can't get a majority to commit it.

B can get that majority with C's help. Once the no-op commits and the
local application catches up, `CheckReadBarrier` succeeds. The driver
advances the apply position even if the application ignores the no-op.
By then B has applied Shirley.

A barrier works during joint consensus. While a learner is still catching
up, `AppendReadBarrier` returns `operation_in_progress`. Keep driving
replication and retry once catch-up ends.

## Pay with a round trip

If readers check the name a thousand times a second, that's a lot
of blank lines in the log. With stable voters and the leader's opening
no-op applied, try `BeginReadQuorum` instead. It queues ordinary
replication requests. `CheckReadQuorum` waits for a fresh quorum and
local apply without adding an entry.

What counts as fresh? A might have a perfectly good reply from B in
its inbox, sent just before we pulled the cable. Check when the driver
queued the **request**:

```text
queue append  →  client asks  →  successful reply    too old
client asks   →  queue append →  successful reply    can count
client asks   →  queue append →  rejection           can't count
```

A configuration change ends the round. Keep ticking and completing RPCs
while you wait, especially with the default one call in flight per peer.

The same timing rule explains why both methods can batch only reads
already waiting when you start. Keep the token with that driver and
batch. Set a client deadline and check after each event. On
`resource_unavailable_try_again`, wait for another event. Stop on term
change, leadership loss, or failure. Start fresh on retry or reopen.

### Check a read in the owner loop

The embedded peer keeps one application read per open voter. Start the
round in the leader's current term. Keep driving timers and packets
until the check succeeds or the caller's deadline passes.

| Language | Start | Keep driving while |
| --- | --- | --- |
| C | `quorumkit_raft_peer_begin_read` | `quorumkit_raft_peer_check_read` returns `QUORUMKIT_RAFT_PEER_PENDING` |
| C++ | `BeginRead` | `CheckRead` returns `false` |
| Python | `begin_read` | `check_read` returns `False` |
| Rust | `begin_read` | `check_read` returns `Ok(None)` |

In C, apply each update and drain the event before checking. Success
uses up the ticket. Read the applied state now. In Rust, `Ok(Some(state))`
borrows that state until the reader finishes. A new round replaces the
previous application read. A membership read has a separate ticket.

The Java replica runs this loop for `readWithQuorum`. Give it the time
left on the request. If the north office is still cut off, it cannot
answer before the deadline.

## Has the south office applied Alice's correction?

Alice has a reply from A with the group, term and index of her change
from Dave to Steve. She walks over to B. She wants to know that B has
processed her correction. B may already have applied Bob's next edit.
It can answer this question without asking for votes.

| Language | Wait for Alice's position on B |
| --- | --- |
| C | Drain each event. Call `quorumkit_raft_peer_check_applied` until it returns `QUORUMKIT_RAFT_PEER_OK`. Keep driving on `QUORUMKIT_RAFT_PEER_PENDING`. |
| C++ | Step B while `b.HasApplied(commit)` is false. |
| Java | Call `b.readAtLeast(commit, remaining)` with the time left on the request. |
| Python | Step B while `b.has_applied(commit)` is false. |
| Rust | Step B on `None`. `b.read_at_least(&commit)?` returns `Some(state)` when B catches up. |

Read the state before the next event. Stop on error or at the caller's
deadline. The index starts at one in each group. It counts every entry,
including no-ops and voter changes. B checks the group and waits for
local application through that index. It checks the term at the index
while the entry is available. A snapshot keeps the term of its last
entry and covers all earlier commits in the group.

Use a position from a trusted reply after application. A proposal can
still be overwritten. Give a replacement group a fresh name. See how a
[new process reads through a voter change](../raft/processes.md#which-entry-removed-b)
using the position from the previous process.

## Who can vote now?

Start again with one voter, A. B joins as a learner. Can the operator
count B's vote yet? Follow [the driver's test][promotion] through four
log entries:

| Index | On A's disk | What happened? |
| --- | --- | --- |
| 1 | Opening no-op | A voted alone. |
| 2 | Joint list | A voted for the old list. A and B voted for the new one. |
| 3 | Read barrier | Both majorities agreed. |
| 4 | Final list | A is waiting for B's reply. |

`GetView` shows the last list on disk at 4. To ask which list the leader
has applied, start a `MembershipRead` on the driver thread. Call
`BeginMembershipRead(now, term, read)` once for this request.

- During catch-up the original voters can confirm a fresh round.
  A learner's reply earns no vote. An ordinary application quorum
  read still waits for the change to finish.
- A joint list or a list waiting for commit needs a new no-op.
  The driver queues it under the current voting rules.
- With one committed list, a fresh round adds nothing to the log.

After a successful start, call `CheckMembershipRead(read, view)` with
an output `MembershipView`. On `resource_unavailable_try_again`, drive
replication and check again before the deadline. A failed check leaves
`view` alone. If a new configuration breaks the round, start a new read.
Do the same after a transfer, leadership loss or reopen.

At 3 the result owns the group name, leader term, apply index 3,
configuration index 2 and both voter lists. A snapshot at 3 moves the
configuration index to 3. It still names the same voters. The leader
also reports its local `target` of A, B. Catch-up can be canceled and a
new leader can drop that target. Wait for one applied list with no
target before [planning another move](../java/placement.md). Save
that view and pass it to [ChangeVoters](./replication.md#add-a-voter)
when the operator approves the plan. Keep the original view with that
approval even if another read shows the same voters.

[See how Lean finds the voters at the read point](../raft/fresh-reads.md#which-list-did-a-read).

## Leader leases

Could A ever use a reply it already has? Suppose the voters promise to
wait before electing anyone else. If A can prove that enough of them
are still waiting, B couldn't have won an election to take Bob's change.
That's the idea behind a lease. Leave `leader_lease_ms` at zero unless
you can enforce **all** of these:

- Authenticate and authorize peer traffic. Set `voter_holdoff_ms` on
  every possible voter, including future voters, before enabling leases.
  Each waits after leader contact or reopen. Keep the wait until every
  old lease expires. No mixed engines that can skip it.
- Set `leader_lease_ms` below `voter_holdoff_ms` or `Open` fails.
  Measure elapsed time across suspend. Even on the fastest voter clock,
  the wait must outlast the longest possible leader window. Allow for
  rate error and resolution. [Check the arithmetic](../raft/leases.md).
- Apply the opening no-op and catch up locally. No voter change or
  leadership transfer can be in progress.

The leader needs a quorum of successful appends covering the committed
configuration. Age starts when the driver **queues** the request.
Waiting for the transport to send it eats into the lease too.
After the client asks, call `CheckReadLease` with fresh time and the
leader term. It advances the clock without running timers. If the lease
is unavailable, start a quorum round or append a barrier.

One tempting shortcut is `ReadAppliedData`. It searches the local
applied log from an index (starting at 1) for the next data entry. A
compacted index gives `result_out_of_range` and an empty range gives
an empty result. On A it might find Steve. That tells us what was in
the log at one point. For today's name we still need a read check.
To find out what happened to Alice's request, look up the
[saved result](../recipes/versioned-value.md).

[promotion]: https://github.com/bringhurst/quorumkit/blob/master/tests/cpp/raft/driver_reads_smoke.cpp
