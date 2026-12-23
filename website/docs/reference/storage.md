---
sidebar_label: Storage and recovery
---

# The write that failed successfully

Your disk writes a vote. Sync reports an error. You stop, reopen the
file, and there's the vote.

May you tell the candidate it won your vote now?

**First make the recovered vote durable.** The next identical request
can match that vote without writing another byte. You might otherwise
promise a vote that disappears in the next crash.

## Open a replica

Implement `Storage` for term, vote, and log. Sync required writes before
returning success. A required write or apply failure stops the driver.
Destroy it and reopen from disk. Make recovered entries and the term/vote
pair durable before the new driver uses them.

1. `Startup::find_snapshot` returns the newest complete, published image,
   already safe to load, if any.
2. Recover the Raft log and term. `Startup::prepare` gets the application
   ready. `Startup::load_snapshot` restores the selected image. Without
   one, start empty.
3. Replay as Raft establishes commit. The tail on disk might still belong
   to a losing leader.

## Move an append to a worker

`ReceiveAppend` writes inline. To move the work:

```text
driver   PrepareAppend(move(request), empty AppendWrite)   [schematic]
worker   std::move(job).Run()
driver   CompleteAppend(fresh time, completion, reply)
```

Move the incoming `protocol::AppendRequest` into the job through
`PrepareAppend`. The job writes term and vote before replacing the suffix.
Send the reply only after `CompleteAppend` succeeds.

Pause events and reads until completion. There's no outbox or deadline.
Defer requests, replies, and timers or let the transport retry. Storage
calls can switch threads and never overlap for this replica.

Before a job starts, `std::move(job).Cancel()` gives you a completion
to return. After it starts, let it finish. Failure or cancellation stops
the driver without a reply. A stale completion can't finish a new job.
The job pins the store. Drain or join the worker before reopening.

## Snapshots

`SaveSnapshot` captures the applied index. Sync and publish the image
before reporting success. Then the driver compacts the log.

For an outgoing offer, publish or open a reader for the requested image.
For an incoming offer:

1. Call `BeginSnapshotInstall` with the metadata. You get a reply or a
   download ID. Stage the bytes off-thread for that ID.
2. Call `CompleteSnapshotInstall` on the driver thread with the same ID.
   Pass no stage on download failure. Otherwise provide verify, publish,
   and load callbacks.
3. The driver rechecks term and commit, verifies the stage, and checks the
   local term at the cut. It publishes, edits the log, loads the image,
   then replies.

A matching term keeps the suffix. A missing term **inside** the log stops
the replica before publication. [Try losing the reply instead](../explanation/snapshots.md).
