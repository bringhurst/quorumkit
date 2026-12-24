---
sidebar_label: Node snapshot callbacks
---

# A perfectly successful snapshot of nothing

Try one small change to the [three-color rehearsal](./handoff.md).
After saving red, ask the Node to take a second snapshot before you
write green. Another success, only this time the callback never ran.

Before chasing threads, check whether anything has changed since the
first picture. Subtract two integers:

```text
gap = applied index − last snapshot index
```

The second call has a gap of zero. The Node reads
`raft_do_snapshot_min_index_gap` at open. Its default is 1, so we need
to apply at least one more entry before the next save. Below that
threshold a manual call succeeds without saving. The same gap controls
periodic capture.

## Save and load

Apply green and try again. With [matching protos](./shim.md), the
runtime records the position and voters. Your callback gets a writer
for the payload files and their metadata. Finish using it **before**
running the save closure. The replica worker is waiting for you, so
waiting for more work on that worker deadlocks.

After loading a stable image, `on_configuration_committed` gets its
voters and index, including on reopen. No callback for a joint image or
a failed load.

## Use a registered store

The callback can use the same writer interface even if you change
where snapshots live. Register a process-lifetime prototype with
`braft::snapshot_storage_extension()` and select it via `snapshot_uri`.
This path needs the snapshot bridge and
a local log. Create and sync separate log and metadata directories first.
Keep the store outside both and outside `<log-dir>.snapshot-stage`, the
POSIX download area next to the log.

- **Open:** return only complete durable images. For an empty live store
  return no reader and set `errno = ENODATA`.
- **Receive:** the shim checks the source, downloads and verifies files,
  then copies them into the private writer directory with `braft::LocalFileMeta`.
  On close, discard failed writers. Sync successful images, metadata,
  and directory changes. Only then may the shim edit the log and load
  through your reader.
- **Serve:** a reader returning a `remote://` URI serves the manifest and
  files at the Node's Raft address. Your store owns access checks and read
  budgets. The shim holds the reader through transfer. Allow close on the
  RPC completion thread.

With `braft::FileSystemAdaptor` headers, accept `snapshot_file_system_adaptor`
through `set_file_system_adaptor` before `init`. The shim passes metadata,
writes, syncs, and closes destination files through it. With `LocalDirReader`
support, a reader without a URI can use the Node file listener via that
adaptor. The reader stays open throughout.

Once the store publishes the image, another voter can [copy it](./copy.md).
The reader has to stay open for the entire transfer. You'll also use
the save callback if you [bootstrap a group](./bootstrap.md) from a
checkpoint.
