---
sidebar_label: External image stores
---

# Can a snapshot be a function?

The front desk offers yesterday's band register to the north office.
The replacement voter asks for bytes 100 through 199. Lose the reply.
Before the retry arrives, Dave saves a correction at byte 100.

Which version of byte 100 should the file opener return?

Yesterday's. A reader needs the exact image in the offer. Switching to
the latest image on retry could give the voter yesterday's manifest
and half of today's file.

## Serve an image

To bind the reader to that image, open `SnapshotFiles` with a manifest
and a file opener. The opener runs on transport workers. For each file,
return its size and a function to fill a byte range. If the size is
unknown, `Payload::read_some` reports how much it read and whether it
hit the end. Expect retries at the same offset.

Keep the image available for the reader's lifetime. Readers serve only
manifest files and obey the [local chunk and byte limits](./snapshots.md).
`LiveRuntime::ExportSnapshot()` takes the same arguments to serve through
the runtime listener. Authorization runs before opening a file. Dropping
the offer's lease stops new reads. In-flight calls can finish.

## Own the whole lifecycle

So far the object store has only served bytes. If it's also where the
replica should look for its last successful snapshot after a crash,
set `DriverOptions::snapshot_backend`. Give each replica its own backend
and download directory. Leave the local capture, load, reader, and prune
callbacks unset.

| Event | Who does what? |
| --- | --- |
| Reopen | Backend reports the durable image before log recovery. |
| Install | Adapter stages and checks files against the offer. On the replica worker the backend publishes, the driver compacts, then the backend loads. |
| Capture or send | Backend captures local images and opens readers for offers. |
| Stop | Cancel outgoing snapshot calls. Join waits for their readers before releasing backend and directory locks. A receiver may finish loading an already published image. |

The backend owns publication, locking, reader lifetime and cleanup.
Keep yesterday's image until the last reader finishes.

Does your application already call `braft::Node`? [Keep the C++
headers](./shim.md) and check which calls the shim can handle.
