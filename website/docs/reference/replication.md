---
sidebar_label: Replication and voters
---

# The second reply came first

The ferry has been out of range for 20 entries. The north office (A)
still has them all. To save a round trip, A sends entries 1–10 and
11–20 without waiting for the first reply. The ferry office (C) saves
both batches in order.

The reply for entry 20 reaches the north office first. A moment later
the ferry confirms entry 10. How far has it caught up?

```text
after reply 2:  max( 0, 20) = 20
after reply 1:  max(20, 10) = 20
```

C checked entry 10 before accepting 11–20. That one check lets A count
the whole prefix through 20 as soon as reply 2 arrives. Reply 1 adds
nothing. Even if C reports a longer log, count only through the end of
the successful request. A hasn't asked about entry 21 yet.

## Fill the pipe

By default A waits for each reply, so you'll need to raise
`max_append_flights` to see this race. Once you let A send several
batches at a time, decide how much work it can leave waiting at C.

| `DriverOptions` | What runs out first? |
| --- | --- |
| `max_append_flights` | Outstanding data requests per follower. Default 1. |
| `max_pending_append_entries` | Entries across those calls. Zero leaves this off. |
| `max_entries_per_append` | Entries in one batch. Default 128. |
| `max_voters_per_append` | Voter IDs across configuration entries in one batch. Default 1,024. |
| `append_bytes_target` | Finish the batch once data reaches this size. One entry can take it over. Zero disables it. |
| `max_bytes_per_append` | Hard cap on data and voter ID bytes per batch. Default 64 MiB. |

Use the same limits on every peer. A follower rejects a batch that exceeds
its entry, byte, or voter limit before it touches the log. A joint
configuration counts each voter ID in both lists, including repeats.

`Submit` checks the data size before writing. `ChangeVoters` checks both
configuration records before catch-up. Leave room for old records on reopen.

Now swap the **requests** instead of the replies. If C hasn't got entry
10 yet, it rejects 11–20. The driver drains outstanding calls and probes
from the last known match. Report timeouts to `Complete` or the drain
can wait forever. Probes, heartbeats, and snapshot installs each run
alone on that stream.

That rejection still tells you C is answering. `last_append_send_ms`
reports the newest send with a current-term reply. `Complete` uses queue
time unless you pass transport send time. Use one clock for reporting.
Raft timers use the driver's event clock.

## Add a voter

The ferry already had a vote while it caught up. What if we want a
fourth machine, D, to earn one? D starts as a **learner**. It receives entries
while A, B and C still make the decisions.

[Read the applied voters](./reads.md#who-can-vote-now). Save the
`MembershipView` with the proposed list. For this change, `expected`
names A, B and C, with no old list and no `target`. Once the operator
approves the move, call `ChangeVoters(now, expected, {"a", "b", "c", "d"})`
on the driver thread.

The driver checks the group, term, configuration index and voter IDs
as it reserves the change. Voter order doesn't matter. If a snapshot
moves the index, read again and get a new approval.

| Result | What to do |
| --- | --- |
| `operation_not_permitted` | Find the leader and start over. Check for a [stale approval](../raft/changing-voters.md#can-bob-still-add-d). |
| `operation_in_progress` | Wait for outstanding entries, a transfer or a voter change to finish. Read again. |
| `invalid_argument` | Fix an empty target list, a duplicate or a bad voter ID. |
| Success | Drive replication. If the lists already match, the driver skips the change. |

The leader keeps D's place through catch-up. Cancellation, timeout or
loss of leadership ends that reservation. Once D catches up, the leader
writes the [joint and final entries](../raft/changing-voters.md) in turn.
`CancelVoterCatchup` works only **before** the joint write. Here's how
the driver decides whether to wait for D:

- `voter_catchup_margin` is how many entries a confirmed learner may trail.
  Zero requires the tip. It must always match through the snapshot base.
- `voter_catchup_timeout_ms = 0` uses the current election timeout.
  `renew_voter_catchup` renews while **every** lagging learner answers
  replication requests within the election window.

### Can A record another fee while D catches up?

The C++ driver pauses proposals during catch-up by default. To let the
current voters keep writing, set `DriverOptions::write_during_catchup`
to `true` before opening the driver. This option applies to data entries.
Read barriers, another voter change and leadership transfer still wait.

Try two voters A and B. Add C and send two fees to all three machines.
Let C save both while B has neither. A still needs B to commit the fees.
If C's answer reaches A at the learner deadline, A cancels the change.
B can still commit the fees with A. See [the two deliveries][fees].

[The proof][learner] follows one reservation in one leader term. A fee
leaves the voter list alone. The commit search counts only the current
voters. Each write leaves room for the joint and final entries. The
leader checks the learner against the latest log and waits for all
pending entries to commit before writing the joint list. New data then
waits until the final list commits.

A growing log can keep a learner behind. Allow time for a quiet interval
or reduce the incoming write rate. A successful write gives no assurance
that the learner will join.

[fees]: https://github.com/bringhurst/quorumkit/blob/master/tests/cpp/raft/driver_guard_smoke.cpp
[learner]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Membership/Learner.lean

### Can the ferry catch up?

In [the ferry experiment][ferry], A and C keep the fee book. B joins as
a learner. A saves one fee at index 2 and offers B a 60 MiB image. Give
B a 5 MiB/s link. The payload alone takes 12 seconds. Allow 18 more
seconds for staging and activation. At ten new 1 MiB fees per second,
how much of the log will B still need?

From the checkout root with CMake, a C++20 compiler, protobuf and the
[build tools](../how-to/build-and-test.md), run:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DQUORUMKIT_BUILD_RAFT_PEER=ON
cmake --build build --target raft_ferry --parallel 4
ctest --test-dir build -V -R '^raft_ferry$'
./build/api/cpp/src/raft/peer/raft_ferry --full
```

The short run uses 4 KiB per unit. `--full` uses 1 MiB. Give the full
run at least 4 GiB free under `/tmp`. Each run starts three file stores
in a temporary directory and removes it after closing the voters. The
clock is virtual. A and C communicate immediately. The host serializes
one call to B at a time. It charges payload time in half-second steps.
The election timeout is 45 seconds and the learner gets 120 seconds.
A checks for a local cut every 20 seconds.

| Run | Fees behind at 30 s | Fees behind at 40 s | What A sees |
| --- | ---: | ---: | --- |
| Continuous writes | 300 | 400 | Third image in flight at 60 s |
| Stop writes at 20 s | 200 | 150 | Final list committed at 70.5 s |
| Same burst, lose the first install reply | 200 | 200 | One covered retry, final list at 100.5 s |
| Keep writing, heal the link at 40 s | 300 | 350 | Final list at 74.5 s |

In the first run every cut passes B's next entry. The host cancels the
third offer. `abandoned` counts its entire packet. The other three runs
allow a [replay delay](../raft/freeze.md#can-b-finish-before-a-cuts-again)
of 80 seconds and 900 units of encoded log bytes. Reaching either
limit lets A cut through entries B still needs.

The last run prints `warning: B fell another 50 fees behind`. B has
applied 50 fees during ten seconds while A took 100 more. Raise B's
rate to 20 MiB/s. At ten MiB/s of net progress, allow about 35 seconds
for those 350 MiB. The last batch before promotion arrives in a quiet
half second. In this run A commits both configuration entries while B
still has two entries to apply. Look for `behind=0 entries=2`.

`sent` counts request bytes queued for B from the first offer through
that sample. `peak` counts the largest such packet. `held` counts local
checks that deferred capture. The application stores the highest payment
number. Every payment adds one, so that number determines all earlier
results. Each successful run reopens B, checks the last receipt and
follows two further cuts. The last line reads
`reopened fees=733 through=736 cuts=2`.

These times describe the schedule. They give no disk latency or live
joining deadline. The packet sizes exclude bridge copies, application
state and the filesystem cache.

[ferry]: https://github.com/bringhurst/quorumkit/blob/master/tests/cpp/raft/ferry.cpp

### What happens to the second learner after an election?

In [the second run][turn], B and D both need A's image of 7. A offers
it to B first. A and C then record 2 more. B loads 7 and its reply
gets lost. At 123 ms D gets the next offer. Does waiting for D give
A more time to keep the old image?

From the same checkout and build directory, run:

```sh
cmake --build build --target raft_ferry_turn --parallel 4
ctest --test-dir build -V -R '^raft_ferry_turn$'
```

Expect one passing case. A starts a 500 ms delay at 113 ms. Both
learners share the alarm at 613 ms. At 224 ms A checks its contacts
after a pause and steps down. C wins the election with A's vote.
The reservation ends. C saves 9 and asks to add B and D again.

Deliver A's packet to D just after C's probe. D has seen the new term
and refuses A's offer. D loads only C's image. B loads 9 after its
earlier 7. The final list has all four voters.

Now add B alone. Keep its successful install reply from 113 ms until
just before the learner deadline at 122 ms. `HeldReply` delivers the
same reply twice at 121, 122 and 123 ms in separate runs. Only 121
starts the joint change. At 122 A expires the reservation first. Even
121 fails to start the change if A cancels or restarts at 114 ms.
B still has 7 in every run.

[turn]: https://github.com/bringhurst/quorumkit/blob/master/tests/cpp/raft/ferry_turn.cpp

### When does the change finish?

Keep ticking once D catches up. The first tick after the joint write
opens a new election window for quorum contact. Commit still needs both
majorities. Confirm completion with a new membership read. Look for
one applied list with A, B, C and D and no `target`. If the caller lost
the reply, do this before asking for another change.

## Can A commit a correction and step down on the next tick?

A and B keep the Registry's sign. Both must save Alice's correction
before A can commit it. A queues Steve at 1,100 ms. B saves the entry
and replies at 1,101 ms. A's worker is busy. It handles the reply just
before running an overdue quorum check. When does A step down?

With a 1,000 ms election timeout, try these three wakeups in
[`DelayedQuorumCheck`](https://github.com/bringhurst/quorumkit/blob/master/tests/cpp/raft/driver_smoke.cpp).
Both voters use the same clock in this example.

| A processes the reply and ticks | Age of the request | A commits Steve | A stays leader |
| ---: | ---: | --- | --- |
| 2,099 ms | 999 ms | Yes | Yes |
| 2,100 ms | 1,000 ms | Yes | No |
| 2,101 ms | 1,001 ms | Yes | No |

B's acknowledgment establishes that it saved the entry. A uses the time
it queued the request to check how recently it heard from a quorum.
The reply could have spent the entire interval waiting for A's worker.
At the timeout A needs a more recent request with a matching reply.
After stepping down it refuses Shirley in the old term.

## Change leaders

Once D is a caught-up voter, `TransferLeadership` can ask it to campaign.
A current-term refusal ends the transfer and lets proposals resume. If
you just want to pause new data locally, use `SetReadOnly`.

To adjust when an election starts, use `SetElectionTiming` for the timers
or `ScheduleCampaign` to request one pre-vote on a follower as well.

A nonzero `voter_holdoff_ms` delays votes, pre-votes, and campaigns after
open or authorized leader contact. A refusal during the wait leaves term
and vote alone. Even a transfer can't skip the wait, so transferring to
another voter returns `operation_not_supported`. Holdoff alone grants
[no read lease](./reads.md#leader-leases).
