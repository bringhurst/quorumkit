---
sidebar_label: File helpers
---

# A reader with no readers

Alice wants the front desk to fetch one file from the north office.
She opens a `braft::LocalDirReader`. Which network port is it on?

None. She opened a directory. When she [copied a snapshot](./copy.md),
the snapshot service registered the reader for her. Follow one file
through the [shim](./shim.md) to see which calls she needs this time.

## Read a file

`file_system_adaptor.h` brings POSIX file and directory helpers,
`braft::default_file_system()`, and buffered sequential read and write
base classes. The default adaptor uses the [local sync rules](./storage.md).
Pass the stock POSIX adaptor via `NodeOptions::snapshot_file_system_adaptor`.
Custom adaptors need a [registered store](./node-snapshots.md).

With `file_reader.h` and `macros.h`, `LocalDirReader` opens a snapshot
through that adaptor. It keeps one file open at a time. Finish reading
it before switching. Overlap a read and you'll get `EAGAIN`. Destruction
closes the file and snapshot.

## Serve it

With `file_service.h`, `util.h`, and the stock service schema, register a
`braft::FileReader` via `file_service_add`. Attach `braft::file_service()`
to a **separate** brpc server with `brpc::SERVER_DOESNT_OWN_SERVICE` and
its own access policy. The Raft snapshot endpoint has its own reader IDs.
Never put both services on one listener.

Once the reader has an ID, a client can ask for a byte range. If the
file has holes, `raft_file_check_hole` enables sparse replies. Removing
the reader stops new calls. Active calls keep their references until
they finish.

## Copy it

With `remote_file_copier.h` and the schema, `braft::RemoteFileCopier`
reads `remote://` into an `IOBuf` or a file through your adaptor.
It preserves sparse offsets, so the holes end up in the right places.
On success it has synced and closed the destination file. On failure
you may have only half a file. Copy into a staging directory first.

Keep the copier and buffer alive through join, even if you cancel.
Cancel stops local work and cancels the RPC. A remote read may still
finish.

## Save a protobuf

If the file you're preparing contains a local metadata record,
`protobuf_file.h` adds `braft::ProtoBufFile`. It writes four big-endian
length bytes followed by the message. That's one way to spot the
difference from an unframed snapshot manifest on the wire.

Serialize saves to the same path. A synced POSIX save syncs the file
and parent directory. Custom adaptors own durability through sync and
rename.

[Start a new group from a checkpoint](./bootstrap.md). Which metadata
row does the first write use?
