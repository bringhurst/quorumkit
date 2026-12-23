---
sidebar_label: File helpers
---

# A reader with no readers

You opened a `braft::LocalDirReader`. Which network port is it on?

None. You opened a directory. Publishing a reader ID is a separate step.
Here are the pieces you get with the [shim](./shim.md).

## Read a file

`file_system_adaptor.h` brings POSIX file and directory helpers,
`braft::default_file_system()`, and buffered sequential read and write
base classes. The default adaptor uses the [local sync rules](./storage.md).
Pass the stock POSIX adaptor via `NodeOptions::snapshot_file_system_adaptor`.
Custom adaptors need a [registered store](./node-snapshots.md).

With `file_reader.h` and `macros.h`, `LocalDirReader` opens a snapshot
through its adaptor. Finish one file before switching. Overlap a read
and you'll get `EAGAIN`. Destruction closes the file and snapshot.

## Serve it

With `file_service.h`, `util.h`, and the stock service schema, register a
`braft::FileReader` via `file_service_add`. Attach `braft::file_service()`
to a **separate** brpc server with `brpc::SERVER_DOESNT_OWN_SERVICE` and
its own access policy. The Raft snapshot endpoint has its own reader IDs.
Never put both services on one listener.

`raft_file_check_hole` enables sparse replies. Removing a reader stops new
calls. Active calls keep their references until they finish.

## Copy it

With `remote_file_copier.h` and the schema, `braft::RemoteFileCopier`
reads `remote://` into an `IOBuf` or a file through your adaptor. It
preserves sparse offsets, syncs, and closes the file before success.
Stage first. Failure can leave a partial file. Keep copier and buffer
alive through join. Cancel stops local work and cancels the RPC. A
remote read may still finish.

## Save a protobuf

`protobuf_file.h` adds `braft::ProtoBufFile`. Four big-endian length bytes,
then the message. Serialize saves to one path. A synced POSIX save syncs
the file and parent directory. Custom adaptors own durability through
sync and rename.
