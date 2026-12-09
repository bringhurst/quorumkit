# Library reference

Link `QuorumKit::QuorumKit` in CMake and include `quorumkit/driver.hpp`.
`Driver` runs one replica on the calling thread. The host chooses the
storage, monotonic clock, transport, and application.

## Replica events

| Call | Use |
| --- | --- |
| `Open` | Select a published snapshot, recover the log and term, prepare the application, and load the snapshot before accepting traffic. |
| `Tick`, `NextDeadline` | Drive elections, heartbeats, quorum checks, and timeouts. |
| `ReceiveVote`, `ReceiveAppend`, `ReceiveTransfer` | Deliver typed requests from authenticated peers. |
| `PrepareAppend`, `CompleteAppend` | Hand the writes for an incoming append to a storage worker. |
| `TakeRequests`, `Complete` | Send outgoing messages and return their tokens with a reply or transport failure. |
| `Submit` | Write a proposal in the caller's expected term. It rejects data larger than `max_bytes_per_append` before writing. |
| `ChangeVoters` | Catch up new voters and begin a joint configuration change. A zero `voter_catchup_timeout_ms` uses the current election timeout when setting a catch-up deadline. Set `renew_voter_catchup` to renew the deadline while every lagging learner answers replication requests within the election window. |
| `AppendReadBarrier`, `CheckReadBarrier` | Commit and apply a no-op before reading application state. |
| `BeginReadQuorum`, `CheckReadQuorum` | Confirm leadership for one read round using fresh replication replies. |
| `CheckReadLease` | Check for a current leader lease before a local read. Disabled by default. |
| `ReadAppliedData` | Find the first data entry at or after an index in the local applied log. |
| `TransferLeadership` | Ask a caught-up voter to campaign. |
| `GetView` | Read the term, role, leader, voter lists, snapshot, commit, and apply positions. A leader also reports its local replication progress for each peer. |
| `SetElectionTiming` | Change local election and heartbeat timers without starting an election. |
| `ScheduleCampaign` | Change a follower's timing and schedule one pre-vote. |
| `SetReadOnly` | Pause new data proposals on this replica. |

A peer's `last_append_send_ms` is the newest send time among appends with
current-term replies. `Complete` uses the queue time by default. A
transport can pass the actual send time for reporting. Use one clock for all
reported send times. The driver uses its own event clock for Raft timers.

Set `append_bytes_target` to finish a batch once its data reaches the
chosen size. A single entry may bring the batch past that size.
`max_bytes_per_append` caps the sum of data bytes and voter ID bytes in
an append batch. `ChangeVoters` checks that the joint and final records
fit before starting learner catch-up. Keep the cap large enough for
entries already on disk when reopening a replica.

Set `max_append_flights` to allow more than one outstanding data append
per follower. The default is one. Each completion still names its own
request. A success advances the match through the last index in that
request. On a gap, wait for outstanding calls to finish and probe from
the last known match. The transport must complete lost calls with a
failure so probing can resume. Heartbeats and snapshot installs run
alone on each follower's stream. Set `max_pending_append_entries` to cap
the total entries in outstanding requests to each follower.

Set `voter_catchup_margin` to allow a confirmed learner to lag that many
entries before it joins the voter list. All added voters must match at
least the current snapshot index. The default requires a match at the
log tip. The margin does not change the quorum required to commit.
The first tick after a joint configuration write starts a new election
window for quorum contact. Call `Tick` when `NextDeadline` is due so the
new voters have time to answer appends. Read and commit rules are unchanged.

Call the driver with nondecreasing times. Drain the outbox after each
event. Application callbacks run on the driver thread. Storage runs there
by default. Callbacks and storage methods must finish without calling
back into the driver or throwing.

Use stable peer IDs in `ReplicaConfig`, voter lists, and request headers.
Resolve those IDs to network addresses in the transport. A replica can
move to a new address or use several addresses without changing the voter
list. Deliver the reply with the original request token, even when the
transport chooses a different address for the next request. A reopened
driver ignores tokens issued by the closed driver. Each pre-vote and
vote request has a ticket for one peer in the current campaign. The
first completion consumes it, including a transport failure.

`voter_holdoff_ms` delays votes, pre-votes, and local campaigns after open
or contact from a leader. This includes campaigns requested by a transfer.
A vote refused during the wait leaves the term and vote unchanged.
With holdoff enabled, a leader refuses transfer to another voter with
`operation_not_supported`. A heartbeat can renew the target's holdoff
right before a transfer request. A current-term refusal from the target
ends an admitted transfer and lets the leader accept proposals again.

Zero keeps the default election behavior. The host must use a clock that
measures elapsed time and authorize leader traffic. This option does not
establish a leader lease for reading application state.

`Appended` means a proposal is durable in the local log. It runs before
inline apply so the host can register a callback for client completion.
A proposal can still be lost if the leader changes before it commits.
Report success after local apply. A failed call can leave the outcome
unknown, so check application state before retrying a non-idempotent
operation.

## Linearizable reads

Call `AppendReadBarrier` after the read arrives. It appends a no-op using
normal Raft replication. Keep the position with this read only. A batch of
reads already waiting when the no-op is appended can share that position.
After driver events, call `CheckReadBarrier` with the position. Wait for
another event on `resource_unavailable_try_again`. On success, read the
application state on the same thread before processing the next event.
Stop waiting on a term change, leadership loss, or driver failure. The host
sets the client deadline. A retry starts with a new barrier.

The no-op is one log entry. It needs a commit quorum and ordered local apply.
The read uses no clock lease or new wire message. An application can ignore
the no-op payload and advance its apply position.

Call `BeginReadQuorum` for a read that needs no extra log entry. The
leader must have applied its term's opening no-op and have a stable voter
configuration. It queues normal replication requests. A successful
append reply counts only if its request was queued after this read round
started. The driver keeps one replication request per peer in flight, so
keep delivering replies and ticking the heartbeat timer while you wait.

The round token belongs to the driver that began the round. Keep it with
the reads that arrived before the round. Check it with `CheckReadQuorum`
after each driver event.
On success, read from the local application on the driver thread. A term
or configuration change ends the round. Use `AppendReadBarrier` for reads
during a voter change. Both read paths need a quorum and ordered apply.
Neither uses a clock lease.

### Leader leases

Set `leader_lease_ms` to enable `CheckReadLease` for a native cluster.
Set `voter_holdoff_ms` on every voter before enabling lease checks. Each
voter must wait after receiving a leader request or reopening. All
possible voters, including new ones, must observe that rule. Keep it in
place until any previously granted lease has expired.

The leader uses the send times of successful appends that cover its
committed configuration. The lease expires as soon as those contacts no
longer form a quorum within the window. It needs the opening no-op and
local apply. Voter changes and leadership transfer prevent reads under
the lease while they are in progress.

The host must authenticate and authorize Raft traffic. Use clocks that
measure elapsed time across suspend. Allow for clock rate differences
and clock resolution when setting the leader window and voter holdoff.
The [proof guide](../explanation/raft-proof-guide) lists the clock and
voter assumptions. Keep leases off if a voter can skip the wait, including
when running an engine that does not implement this lease protocol.

After the read arrives, call `CheckReadLease` with a fresh time sample
and the leader term. The check advances the local clock without running
any timers. On success, read application state before processing another
driver event. On an expired or unavailable lease, use a fresh read quorum
or a read barrier.

## Follower append on a storage worker

Use `ReceiveAppend` for inline writes. For a storage worker, move the
incoming `protocol::AppendRequest` into `PrepareAppend` with an empty
`AppendWrite`. Send the job to the worker and call `std::move(job).Run()`.
Return the completion with a fresh clock sample to `CompleteAppend` on the
driver thread. Send the append reply only when that call succeeds.

The job writes term and vote before replacing the log suffix. While it
is pending, pause protocol events and reads on this replica. The driver
has no next deadline and releases no queued requests until completion.
Defer incoming requests, timer events, and transport completions or let
the transport retry them. Storage must permit the switch between the
driver and worker threads. No two storage calls for this replica overlap.

Call `std::move(job).Cancel()` for a job that has not started. Return that
completion to stop the driver. Once a job starts, let it finish. A failed
or canceled write stops the driver without a reply. Close and reopen the
store before retrying. The job keeps the old store open on shutdown. Drain
or join the worker before opening a new owner for the same directory.
A completion from a different job or driver cannot finish the current job.

## Storage and recovery

Implement `Storage` for term, vote, and log. Return success from a write
only after it is durable. The driver can update its private state before
a required write. It stops on a required write or apply failure. A failed
write or sync can leave the proposal in the log. Destroy the driver and
reopen from disk to recover. Make the recovered term, vote, and log
entries durable before the new driver can use them. A repeated vote or
append can match what it finds without a new write. Use an operation ID
or check application state before retrying.

When opening, `Startup::find_snapshot` returns the newest complete
published snapshot. The snapshot needs to be safe to load before this
callback returns it. `Startup::prepare` prepares the application and
`Startup::load_snapshot` restores the selected state. Without a snapshot,
start with empty application state. Replay only as Raft establishes
commit. The durable log can contain uncommitted entries.

Set `Startup::following_changed` to observe the leader this replica follows.
The callback runs on the driver thread before delivering entries from a new
leader. An empty value clears the leader. The host handles failure and stop.

## Snapshots

Use `SaveSnapshot` to capture state at the driver's applied index. Sync
and publish the snapshot before returning success. The driver then compacts
the log.

Publish or open a reader for the indicated snapshot when the outbox asks
to send one. On receive, call `BeginSnapshotInstall` with its metadata.
If the driver returns a download ID, stage the payload off-thread. On the
driver thread, finish it with `CompleteSnapshotInstall` and callbacks to
verify, publish, and load the staged data. The driver checks the term and
commit index again, publishes, updates the log, loads the application,
and then returns a reply. Report download failure with no staged data.

## Low-level interfaces

Link `QuorumKit::Core` and include `quorumkit/replica.hpp` to call the
Lean transitions from C++. Language bindings can link `QuorumKit::C` and
include [`quorumkit.h`](https://github.com/bringhurst/quorumkit/blob/master/c/include/quorumkit.h).

| Interface | Use |
| --- | --- |
| `Replica::Create` | Recover the term, vote, and last log position. |
| `GetStatus` | Read the term, vote, role, and last log position. |
| `BeginPreCampaign`, `BeginCampaign` | Start an election round using the active voters. |
| `PreVote`, `RequestVote` | Check a candidate's term and log position. |
| `AppendEntries` | Check the matching prefix and return the log edit and commit index. |
| `AppendLocal`, `LeaderCommit` | Advance the leader's log and commit entries using durable matches. |
| `HasLeaderQuorum` | Check contacts against the leader's active voters without changing state. Include the local peer if it counts as a contact. |
| `AppendMembership`, `MembershipCommitted` | Enter joint consensus and finish a voter change. |
| `InstallSnapshot` | Check the snapshot position and decide whether to keep the log suffix. |

When calling the Lean transitions directly, sync the term, vote, and log
edit before acknowledging a request. Keep the handle on its creating
thread.
