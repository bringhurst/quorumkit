# Which fee reached the local queue?

A stores the fee book at 7. The worker pins its image through index 2.
A can now save 9 at index 3. Which book will the worker find when it
opens its first copy?

From the checkout root, use CMake, a C++20 compiler, Lean, protobuf,
zlib and OpenSSL 3.5 or later:

```sh
cmake -S . -B build -DQUORUMKIT_BUILD_RAFT_PEER=ON -DQUORUMKIT_BUILD_BACKUP=ON
cmake --build build --parallel 4 --target raft_backup_queue
ctest --test-dir build --no-tests=error --output-on-failure -R '^raft_backup_queue$'
```

The test removes the voter directory before opening the copies. Expect
one passing case. `first` contains 7 and request 41's result. `later`
contains 9 and both results. The interrupted copy has no ready marker.
A second attempt with the same job ID fails.

## Ownership

The host provisions a private queue directory outside the voter store.
It owns the enrollment record that binds a group lifetime to `instance`,
the source voter, the application format and the retry policy. Give each
job a fresh name. Use 1 to 128 lowercase ASCII letters, digits, hyphens
or underscores for instance and job names. Never change the directory
or run an independent writer underneath a job.

1. Construct `Copy` on a worker. The directory lock covers one reservation.
   Charge existing files, including interrupted jobs. Allow for the largest
   native image, marker, length fields and allocation rounding. Check the
   volume reserve separately. The host must account for concurrent writes
   and filesystem overhead on the same volume.
2. Call `Pin` on the voter owner after draining all application work. The
   owner checks the minimum index, identity, format, cut and voter lists.
   A job with no suitable snapshot ends at `kNotReady` and releases its slot.
3. Hand ownership to the worker. The first `Step` writes `image`, syncs
   the file and directory and releases the image reader. The second reads
   the file back and publishes `ready` after checking the copy. Close the
   job on any exception. Resolve an uncertain publication with `OpenReady`.

## What does ready mean?

Both files start with a four-byte big-endian length. `image` holds the
checked `QKRI` record. `ready` contains `QKBJ`, version byte 1, instance,
job, group, application format, term, last included index, image record
length and the 64-byte SHA3-512 digest of that record. Each string starts
with a four-byte byte count. The three integers after the format occupy
eight bytes each. All integer fields use network order.

`OpenReady` checks the selected job by name. It needs the original
instance and format. It verifies the full marker against the image and
syncs the directory names before returning. An incomplete job can stay
on disk for inspection. Never treat the newest directory name as proof
of coverage.

This internal queue holds plaintext on a trusted volume. The digest
checks the local copy for damage. The application still has to check
its saved results. A remote recovery point requires a separate protected
upload, verification and receipt in the operator's inventory.

## What if the destination loses a reply?

`Destination::Create` gets the key, byte count, reader and deadline.
The directory adapter streams into a private file and checks sync and
close. Linux `RENAME_NOREPLACE` and macOS `RENAME_EXCL` leave a competing
writer's object alone. Sync the parent after the rename.

`StoreExact` reads the key after every create. If the name already
exists or the reply was lost, the length and every byte must still match.
A short read, a different byte or a missing key leaves the part unconfirmed.
A deadline can expire while the filesystem is busy. Check the same key on
the next attempt. The worker checks cancellation between chunks. The host
must arrange for a blocked filesystem call to finish or report an error.

`raft_destination` runs these checks on a memory provider and a private
directory. It also lets another writer create the same key during a copy.
Only the first complete object can win.

## Which key opens the December copy?

The worker borrows a 32-byte recovery key from the operator. Keep it
separate from peer keys. Record its reference in the recovery inventory
and keep older keys available while their backups are in use.

Version 1 of `QKBP` uses OpenSSL AES-256-GCM. Each object starts with
`QKBP`, the version byte and a fresh 12-byte random nonce. A 16-byte
tag follows the ciphertext. The authenticated data includes the version,
key reference, source instance, job ID and object kind. A part also names
its zero-based part number. `Unseal` gives the caller a complete verified
object only after the tag check succeeds.

`raft_protection` reads a December part after writing a January part
with a different key. It checks each field, a truncated object, an empty
manifest and an 8 MiB part. Never deploy the synthetic test keys.
