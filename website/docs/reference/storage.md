---
sidebar_label: Storage and recovery
---

# The write that failed successfully

B tries to save its vote for A. The sync reports an error, so B stops
without replying. You reopen the file and there, plain as day, is A's
name. Just then A asks again.

Would you send back a yes? Imagine the name is still sitting in the
operating system's cache. The second request matches the vote you just
read, so the driver can grant it without writing another byte. One power
cut later B has forgotten a vote that A is counting.

That's why the store must **make the recovered vote durable** before it
lets the driver see it. The same problem can hide in a recovered log.

## Open a replica

Implement `Storage` for the term, vote, and log. Sync required writes
before returning success. If a required write or apply fails, the driver
stops. Destroy it and reopen from disk. Here's how the application and
Raft get back to the same place:

1. `Startup::find_snapshot` returns the newest complete, published image,
   already safe to load, if any.
2. Recover the log and the term/vote pair, making both durable before
   use. `Startup::prepare` gets the application ready. If there's an image,
   `Startup::load_snapshot` restores it. Otherwise start empty.
3. Replay as Raft establishes commit. The tail on disk might still belong
   to a losing leader. Applying everything you found could put Steve on
   the cover even if no majority ever agreed on the name.

## Move an append to a worker

Once B is running, A can send it new entries. Normally `ReceiveAppend`
writes them on B's driver thread. If that thread also serves other
replicas, one slow sync can delay everybody's timers. Here's how to
move just the disk work:

```text
driver   PrepareAppend(move(request), empty AppendWrite)   [schematic]
worker   std::move(job).Run()
driver   CompleteAppend(fresh time, completion, reply)
```

Move the incoming `protocol::AppendRequest` into the job through
`PrepareAppend`. The job writes term and vote before replacing the suffix.
Send the reply only after `CompleteAppend` succeeds.

While the worker is writing, B can't yet say which log it has. Pause
B's events and reads until completion. It has no outbox or deadline.
Defer requests, replies, and timers or let the transport retry. Storage
calls can switch threads and never overlap for this replica.

Before a job starts, `std::move(job).Cancel()` gives you a completion
to return. After it starts, let it finish. Failure or cancellation stops
the driver without a reply. A stale completion can't finish a new job.
The job pins the store. Drain or join the worker before reopening.

## Snapshots

The Registry has a million edits on file. How many must the ferry
replay every time the engine starts?

`SaveSnapshot` gives you the applied index. Capture the state
at that index, sync it, and publish the image before reporting success.
Only then does the driver compact the log.

Return failures from the callback. If a rename may have succeeded,
report `published = true` with the error. An exception during publication
can lose that distinction. The driver drops queued requests, stops and
passes the exception back to the owner. The same rule applies when a
receiver loses control during `CompleteSnapshotInstall`. Send no reply.
Reopen the store to find the durable image and log.

Use `Driver::GetLogUsage` between events to count entries above the
last cut. `since_snapshot` ends at the driver's applied index. `waiting`
starts at the next entry and includes the tip. Finish the application
callbacks before capturing state. A worker that owns the log makes
the query return `operation_in_progress` and leaves the output alone.

A file voter also reports encoded bytes. The [segment index](/compat/braft/storage#why-are-the-old-segments-still-here)
counts a four-byte command as 28 bytes. After a restart the command can
start in `waiting`. When a new leader commits an opening no-op, both
records move into `since_snapshot` for a total of 52 bytes. A custom
store can implement `LogStorage::BytesThrough` using its own index.
Without that index the byte counts are absent.

### When should the owner freeze the next image?

Set `SnapshotPolicy::max_log_bytes` to 52 and `min_gap` to 2. At the
first four-byte fee after a cut, `Driver::PlanSnapshot` sees 28 bytes
and one applied entry. A routine check returns `kWait`. After the
opening no-op takes the count to 52 bytes and two entries, it returns
`kBytes`. The plan includes the `LogUsage` sample that explains it.

`max_log_entries` and `max_log_bytes` are independent triggers. Either
one needs the minimum gap. `max_age_ms` starts at the first applied
command or voter change. A no-op leaves that clock alone. If the
oldest change reached the driver at 30 ms and the age limit is 10 ms,
the alarm is due at 40 ms even if the gap still needs another entry.
A surviving entry from a previous open has no trustworthy time. An age
policy requests an early cut with `kRecovered` when that entry applies.

Use the driver's monotone millisecond clock. Pass `SnapshotCheck::kRoutine`
on an ordinary event. If `Due()` is false, check `deadline_ms` before
scheduling another visit. `kMissingBytes` can still carry an age alarm.
`kClockLimit` means the next deadline would overflow. A manual or pressure
check can bypass the gap. Every capture still needs a new applied index.
The default policy has no automatic triggers.

For a live voter, configure the snapshot reader and finish any pending
application work. Use these calls to inspect a routine check:

| Host | Policy type | Check the current log |
| --- | --- | --- |
| C | `quorumkit_raft_snapshot_policy` | `quorumkit_raft_peer_plan_snapshot(peer, now, &policy, QUORUMKIT_RAFT_SNAPSHOT_ROUTINE, &out)` |
| C++ | `raft::SnapshotPolicy` | `peer.PlanSnapshot(policy, raft::SnapshotCheck::kRoutine, now)` |
| Java | `SnapshotPolicy` | `replica.planSnapshot(policy, SnapshotPolicy.Check.ROUTINE)` |
| Python | `raft.SnapshotPolicy` | `peer.plan_snapshot(policy)` |
| Rust | `SnapshotPolicy` | `peer.plan_snapshot(now, policy, SnapshotCheck::Routine)?` |

Use whole milliseconds for the age. Rust returns an `Instant` on the
same clock as `now`. Java and Python read the clock on the owner thread.
A Java caller can receive a plan after the owner has moved on to another
event. The next save takes its own cut. Check the [save result](../raft/last-update.md#did-the-save-finish)
for the position that actually reached disk.

The query uses [the same rule][trigger] as `quorumkit_raft_plan_snapshot`
in `<quorumkit/raft/policy.h>`. It does no work on the disk and starts no
timer. [Reserve a snapshot slot](../raft/freeze.md) and finish applying
through the sampled position before saving. If another event runs first,
check again.
The [proof][trigger-proof] checks that every requested cut leaves a
representable successor and that each alarm lies in the future.

[trigger]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/Capture.lean
[trigger-proof]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Snapshot/Capture.lean

### Reserve before encoding

A fee book and a printer share a volume. A freezes the book at 7. Can
the printer take the same memory if the book's encoder times out? Keep
the slot charged until the worker gives up its buffers. The printer can
still save a required vote while it waits.

In C, include `<quorumkit/raft/capture.h>`. Open one pool per process
and volume with `quorumkit_raft_capture_pool_open`. Set the maximum
number of encoders, total memory, staging bytes and the reserve for
required writes. Measure free space outside the voter. Account for
other processes and the log growth you expect during this job.

Call `quorumkit_raft_peer_reserve_capture` on the voter after draining
its application work. `RESERVED` returns the inclusive applied index
and a ticket. Freeze the matching state before the next voter event.
Check the encoded candidate and call `quorumkit_raft_peer_publish_capture`
on the original owner. Drain the effects. Release the buffers before
`quorumkit_raft_capture_ticket_close`, even after an error. Close the
pool when all reservation calls have returned.

In C++, include `<quorumkit/raft/capture.hpp>` and share a
`raft::SnapshotPool`. `Reserve` returns a `Skipped` reason or a move-only
`Ticket`. Keep the ticket with the immutable copy. `Publish` returns the
actual cut. An empty result means the voter changed, the applied prefix
moved or the ticket expired. Drop the ticket and check again. A caller
asking for a minimum can also get `kUnchanged` with the published base
that already covers it.

Use one monotone millisecond clock per pool. A byte rate needs a burst
large enough for a whole stage. Only elapsed time refills the bucket.
For C voters that count from separate opens, pass the shared `pool_ms`
with `has_pool_ms` set. The pacing alarm uses the pool clock. Job and
age deadlines use the voter clock. A tie expires the job.

### Install on a follower

Suppose the ferry (C) has been offline since entry 6. The leader may
have discarded the entries C needs, so it offers an image instead. On the sending side,
publish or open a reader for the requested image. On the receiving side:

1. Call `BeginSnapshotInstall` with the metadata. You get a reply or a
   download ID. Stage the bytes off-thread for that ID.
2. Call `CompleteSnapshotInstall` on the driver thread with the same ID.
   Pass no stage on download failure. Otherwise provide verify, publish,
   and load callbacks.
3. The driver rechecks term and commit, verifies the stage, and checks the
   local term at the cut. It publishes, edits the log, loads the image,
   then replies.

C can keep the entries after the cut if its term there matches the
image. If the term is unreadable **inside** the log, C stops before
publication. Otherwise it might throw away the wrong entries.

Even a perfect install leaves one more job for A. It has to work out
[how far C got](./replication.md) from replies that can arrive out of
order or [disappear altogether](../raft/snapshots.md).
