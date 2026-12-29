---
sidebar_label: Copy a snapshot
---

# This URL expires when you close a file

Alice sends the front desk a `remote://` URI for the band register
and closes the reader. Can the front desk start the copy tomorrow?

No. The URI names a live reader. Keep it open through the last byte.
Suppose the front desk gets half the file before Dave adds blue and
the north office saves a new image. The reader pins the version that
ends with green. The second half must come from that same image.

## Make a local image available

Let's follow the lifetime of one reader, starting with the writer
that makes its files. With snapshot protos, `braft::SnapshotStorage::create`
and `destroy` accept `local://`. Add `snapshot.h` and matching service
schemas for the stock `braft::LocalSnapshotStorage`,
`braft::LocalSnapshotWriter`, and `braft::LocalSnapshotReader` layouts.
The factory uses POSIX. Custom filesystems and metadata-only witness
copies aren't supported here.

1. Write into the private staging directory. `add_file` takes relative
   names without empty, `.` or `..` components. Root metadata and its
   temporary names are reserved. List and close every payload file.
   `sync` writes file metadata. Closing the writer syncs and publishes.
2. Call `AttachNodeServices` [before starting the server](./node.md).
   Check that the authenticated user may read from the requested reader ID.
   Call `set_server_addr` before opening the reader. `generate_uri_for_copy`
   registers the reader. Keep the reader and service alive through the copy.
3. From a trusted source use `copy_from` or `start_to_copy_from`. The
   factory stages and syncs before publishing. It refuses older images.
   `cancel` can stop a transfer before publication begins.
4. For async copies, `join` before checking status. With copier headers
   and schemas the result is `braft::LocalSnapshotCopier`. Close the
   `get_reader` result and copier separately before closing the store.
   The role variant's `bool` constructor can also make an idle copier.

Curious what actually crossed the wire? The remote manifest is an
unframed protobuf without source markers. `braft::LocalSnapshot`
describes those files and metadata, so its local path is empty. On
disk, `braft::LocalSnapshotMetaTable` syncs local saves when built with
`snapshot.h`, `protobuf_file.h`, and both storage and file schemas.

## Two kinds of throttle

The longer a copy takes, the longer the sender has to keep the reader
alive. You can control how many copies run together and how fast they
move. Share `NodeOptions::snapshot_throttle` across nodes. They take
a reference on open. `braft::ThroughputSnapshotThrottle` shares credit
by time slice.

| Budget | What waits? |
| --- | --- |
| Task slots | Sender through install RPC, receiver through download. `raft_max_install_snapshot_tasks_num` limits follower tasks. |
| Bytes | Retry after the throttle interval. Manifests are free. `raft_minimal_throttle_threshold_mb` sets the floor in MiB/s. |

Set `raft_enable_throttle_when_install_snapshot=false` before open to skip
byte accounting. Slots still apply. Registered stores receive
`set_snapshot_throttle` before `init`. Implement it for your own service.
Use `set_snapshot_throttle` for standalone copies. Each takes the byte
policy at start. You limit parallelism.

To reuse regular files with matching names and content checksums, set
`NodeOptions::filter_before_copy_remote` or `set_filter_before_copy_remote`.
Otherwise the receiver fetches them. Linked files share bytes, so copy
before writing.

[Send just one file](./files.md). Does opening a directory give the
front desk a reader ID?
