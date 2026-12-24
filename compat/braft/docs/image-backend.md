---
sidebar_label: External image stores
---

# Can a snapshot be a function?

Imagine serving yesterday's image straight from an object store. A
reader asks for bytes 100 through 199, the reply gets lost, and the
reader asks for those bytes again. In between, the shop saves today's
image. Which bytes should your function return?

Yesterday's. The reader needs the exact image you offered, even if
another save has finished. Otherwise it could end up with a manifest
from yesterday and half a file from today.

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

Publication, locking, reader lifetime, and cleanup belong to the backend.
A function that returns whatever happens to be current just failed the
second request for byte 100.
