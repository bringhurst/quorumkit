---
sidebar_label: Node snapshot callbacks
---

# A perfectly successful snapshot of nothing

You called snapshot. It returned success. Your save callback never ran.

Before chasing threads, subtract two integers:

```text
gap = applied index − last snapshot index
```

Below `raft_do_snapshot_min_index_gap` the manual call succeeds without
doing another save. The Node reads it at open. Default 1. The gap also
controls periodic capture.

## Save and load

[Build with the matching protos](./shim.md). The runtime writes position
and voters. Add payload files and metadata through the writer. Finish
using it **before** running the save closure. The replica worker is
waiting for you. Waiting for more work on that worker deadlocks.

After loading a stable image, `on_configuration_committed` gets its
voters and index, including on reopen. No callback for a joint image or
a failed load.

## Use a registered store

Register a process-lifetime prototype with `braft::snapshot_storage_extension()`
and select it via `snapshot_uri`. This path needs the snapshot bridge and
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

[Set transfer limits](./copy.md#two-kinds-of-throttle) or
[bootstrap a group](./bootstrap.md).
