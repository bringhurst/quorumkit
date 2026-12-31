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

## Can another office read the copy?

`Remote` connects a worker to `Serve` over the QuorumKit TLS transport.
Give the server, writer and reader separate keys and a private roster
for `archive.<instance>`. Each side pins the other side's certificate.
The writer can create and read objects. The recovery reader can only
read them. Keep the recovery key with the workers. The server stores
the protected bytes under the same names as the directory adapter.

`QKAR` version 1 sends one object per call. The worker checks the key
and size before allocating space. Allow for a whole object in memory
on each side plus transport copies. Parts use up to 8 MiB plus 4 KiB of
framing. The manifest limit is 32 MiB. The server runs one store call
at a time. A slow disk can outlast the caller's deadline. On timeout
check the same key before retrying.

With the tools above, Boost headers, Python 3.11 or later and the
OpenSSL command on `PATH`, run from the checkout root:

```sh
cmake -S . -B build -DQUORUMKIT_BUILD_RAFT_PEER=ON \
  -DQUORUMKIT_BUILD_BACKUP=ON -DQUORUMKIT_BUILD_TRANSPORT=ON
cmake --build build --parallel 4 --target raft_remote_archive
ctest --test-dir build --no-tests=error --output-on-failure -R '^raft_remote_archive$'
```

Expect one passing case. The test opens three loopback endpoints. It
runs the same creation checks as `raft_destination`, saves the fee of
7 and restarts the server. The writer's key, voter and queue have gone.
The reader checks request 41's result and tries to add a new object.
The server refuses that write.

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

## What reached the second directory?

`Prepare` splits one checked `QKRI` record into 8 MiB parts. A short
last part ends at the last byte of the record. Empty application state
still has a zero length in the record. The worker saves the protected
parts under `.outbox` in the private queue before it starts an upload.
A restart checks the existing parts. Once the protected manifest exists,
a missing part stops the job. Retrying with a new nonce would change the
bytes under an existing name.

The manifest starts with `QKBM` and version byte 1. It records the
protocol, instance, job, group, format, key reference, capture time in
UTC milliseconds, cut, record length and part count. For `native-raft`
the cut contains the term and index. For `direct-paxos` it contains
the last applied slot, first slot with saved results and a SHA3-512
fingerprint of the fixed policy. For `braft-files` it contains the
term, index, total payload length, file count and SHA3-512 digest of the
file table. String lengths, part counts and file counts use four bytes.
The other integers use eight. All use network order.
The SHA3-512 digest of the record comes next, followed by the digests
of the protected parts in order. The record length fixes every range.
The worker seals the whole manifest and puts its digest in the plan.

`Upload` checks the protected bytes at each destination key and writes
the manifest last. `Verify` needs the trusted plan, key and destination.
It checks each object before assembling the private application image.
`raft_archive` stalls the first upload after one part, finishes the
second upload and loses the first manifest reply. It checks both books
with the voter and queue gone. The two selected cuts still give 7 and 9.

`Transfer::Step` handles one part or the manifest. `VerifiedParts` counts
complete read-backs saved in `delivery-<destination>` for this job.
On restart check every earlier part by key. Then resume at the first
part without a saved result. Each destination has its own record. A
worker holds the job directory lock through the attempt and releases
the queue lock before each provider call.

The worker saves intent before the manifest call. If the owner cancels
before intent, the parts stay private to the job. A cancellation after
an uncertain call permits only a read of that manifest key. A missing
object leaves the transfer in `kReconcile`. Reopening a canceled job
cannot issue another create. Keep the delivery records and operator
inventory safe from deletion and rollback.

## Can the worker check a direct Paxos book?

Bob paid 7 in slot 1. A worker pins that checkpoint. The voter saves
9 in slot 2 before the worker encodes the first book. The second upload
finishes first. Which receipt names the latest recovery point?

Run from the checkout root with the same tools as the Raft queue:

```sh
cmake -S . -B build -DQUORUMKIT_BUILD_RAFT_PEER=ON -DQUORUMKIT_BUILD_BACKUP=ON
cmake --build build --parallel 4 --target paxos_archive
ctest --test-dir build --no-tests=error --output-on-failure -R '^paxos_archive$'
```

Expect one passing case. It checks counts and named sets. The worker
reads 7 and 9 after deleting the queue. Coverage stays at slot 2.
`TillRecoveryTest` in the Java build with `-Pbackup=true` sends the same
records through the worker and checks request 41's original result.

1. Give `CheckpointArchive` the trusted policy. Keep its enrollment in
   a private inventory for this instance and destination. Reserve the
   maximum 8 MiB state and 2 KiB for metadata before taking a pin.
2. Ask the voter to pin its latest published book after applying a
   complete step. Release the pin after encoding the [application
   record](../../../../website/docs/paxos/checkpoint.md#which-book-did-the-worker-copy).
   `CheckpointJob::Finish` checks the bytes and the saved results before
   marking the job ready. The `QKJC` version 1 marker names the instance,
   job, group, format, Paxos cut, record length and digest.
3. `Prepare` checks the copy against the enrollment. `Upload` uses the
   same immutable part names, deadlines and progress records as Raft.
   `Confirm` verifies the destination bytes and the application's result
   table before syncing the receipt. `Verify` can recover the book from
   that receipt offline. Neither operation creates an acceptor.

## Can the worker finish after braft prunes the source?

Bob paid 7 through index 20. The worker pins that directory. The voter
saves 9 through index 21. Which files survive the next cleanup pass?

Run from the checkout root with the tools listed above:

```sh
cmake -S . -B build -DQUORUMKIT_BUILD_BRAFT_COMPAT=ON -DQUORUMKIT_BUILD_BACKUP=ON
cmake --build build --parallel 4 --target braft_archive
ctest --test-dir build --no-tests=error --output-on-failure -R '^braft_archive$'
```

Expect one passing case. The first cleanup pass leaves both directories
in place. After `FileJob::Finish` only 21 remains. The worker removes the
source before preparing the upload. With the queue gone, the application
reads 7 and request 41's saved result from the archive.

1. Reserve the maximum payload plus 17 MiB for the file table, the marker
   and space for allocation rounding. A 1 TiB payload limit exceeds a
   512 MiB queue. `InsufficientSpace` reports the required and available
   byte counts. Budget separately for protected parts and recovery.
2. Under the voter lease, match the enrolled source and format. Pass
   `Pin` the latest published directory after activation. It locks the
   reader and checks the position, both lists and every file row. Keep
   the files immutable. This path refuses external references.
3. `Finish` reads 128 KiB ranges through `SnapshotFiles`. The application
   checks the pinned files read-only. After syncing the copy, the worker
   releases the reader and checks the private bytes before marking the
   job ready. `QKJF` version 1 identifies the job, cut, length and digest.
4. `FileArchive::Prepare` reads the stream in parts. Its `QKBF` version 1
   table records the job, braft transfer manifest, ordered payload digest,
   local source flags and eight-byte file lengths. The payloads follow in
   manifest order. Empty files have rows and consume zero payload bytes.
5. `FileArchive::Verify` extracts into a fresh directory on a private
   scratch volume. `Confirm` records coverage only after the loader has
   checked the application and retry records. The directory lasts through
   the callback. Follow [stock bootstrap](../../../../compat/braft/docs/bootstrap.md)
   to initialize every member of a new group from the same book.

## Which position belongs to a replacement group?

The old group saved 9 and both fee results at term 8, index 21. Its
voter lists still describe a joint change. The replacement has three
new identities. A starts alone. Which cut can A send to B?

Run this disposable drill from the checkout root on macOS or Linux:

```sh
cmake -S . -B build -DQUORUMKIT_BUILD_BRAFT_COMPAT=ON -DQUORUMKIT_BUILD_BACKUP=ON
cmake --build build --parallel 4 --target raft_recovery_claim raft_seed raft_seed_power
ctest --test-dir build -V --no-tests=error -R '^raft_(recovery_claim|seed|seed_power)$'
```

Expect three passing cases. A's own opening entry gives it term 2,
index 1 and the single voter A. `raft_seed_power` interrupts the process
26 times at directory syncs. Twenty attempts reopen. Six stop for
review because creation started and the voter lacks a complete store.
The child exits leave the names visible at the time of the interruption.
`raft_seed` also checks both possible names after a lost publication.

This procedure needs an operator who has fenced the old processes,
restarts, routes, controllers and external writers. Reconcile later
payments, calls with unknown outcomes, leases, sessions and effects.
Keep client traffic and automatic application work off. The seed path
copies application bytes unchanged. Use it only if the application can
check the saved results and prevent old authority from taking effect.
Keep stock braft on its [own bootstrap procedure](../../../../compat/braft/docs/bootstrap.md).

1. Allocate one private workspace per target on a local volume with
   durable syncs. Protect it from changes, copies and rollback. Keep
   the recovery decision and ticket independently. The operator owns
   the global assignment of target names. A local directory lock only
   excludes a second writer to that directory.
2. `Approval::Issue` ties the ticket to the workspace, owner generation,
   original receipt, new instance, group, ordered roster and references
   to approval, fence and loss records. `Claim::Create` requires an empty
   workspace. `Claim::Resume` checks `approved` against the ticket. An
   unreadable record or a different decision stops recovery.
3. `Download` reads and authenticates the archive. The application checks
   the old book and retry table before the worker syncs `verified`. A
   restart checks that copy against the decision. Only A needs the copy.
   The archive can go offline now.
4. Check `Seed::Source` before `Begin`. Create writes `import`. Resume
   requires that record. `Build` writes `starting` before creating a
   voter in `building`. Once `starting` exists, only reopen is allowed.
   Leave a failed reopen closed for investigation. Never remove a marker
   or reset a voter to make another attempt.
5. `Build` runs a private one-voter election and saves the book through
   the ordinary snapshot path. `Reopen` starts a fresh reader. Decode
   the returned bytes from empty application state and verify the results
   again. Any failure ends the attempt. `Publish` records `reopened`,
   renames the store to `seed`, syncs the workspace and writes `published`.
   A missing reply can resume the same import before the voter starts.
6. The receipt identifies the old and new groups with separate positions.
   A future owner opens `seed` as an ordinary voter. Keep clients closed
   through both learner promotions, failover and external reconciliation.
   This drill ends before the first promotion.

## What if Alice lost the reply to the first promotion?

`Controller` records the intent before the call. A restart with that
intent still pending permits a fresh read. Never repeat the promotion
on the strength of a missing reply.

Give the controller its own private directory outside the seed and the
archive. Keep it available during handoff. Use the operator's original
ticket to resume. The `controller` marker in the workspace assigns one
journal to this decision. If the first save stops between that marker and
the `recovery` file, keep both directories for inspection.

For each action, call `Begin` with a fresh applied membership read and
one application check per required voter. Pass that exact membership
view to the guarded change. After the action, call `Finish` with a new
reading and the durable host evidence. A successful result records the
actual receipt when one exists. After a lost reply, a stable new roster
can confirm progress while the final entry's position stays unknown.

* `kWait` means a learner, joint change or application needs more time.
* `kInspect` leaves the intent pending. An old stable list, an unexpected
  voter, a stale reading or a different book needs investigation.
* `kConfirmed` moves to the next action. Reopen after any storage error
  to check which record reached disk. Each `QKRC` version 1 record
  contains the decision, ordered intents and their available evidence.

The controller checks the order of both starts and promotions, the
handoff to B and C, A's return, reconciliation and release. The host
owns the guarded calls and the client gate. It authenticates each voter,
checks the disk identity, gets fresh quorum reads and records the
external actions. Keep the gate closed on any error. Require the same
decision and `Released()` before exposing the new group after restart.

Run `raft_recovery_steps` with the seed build. It uses synthetic readings
to lose the first reply and check the second one. `raft_controller_power`
fails each of 16 saves before rename, after rename and at directory sync.

`raft_seed_handoff` runs disk-backed endpoints on a virtual clock. Lose
B's install reply and reopen B. Interrupt C before its first publication.
Stop A during each joint change after the new voter saves its entry.
A reopens from its own disk and finishes both changes. The controller
confirms the final lists without repeating either request. The run also
checks that C's empty disk cannot take B's place in the two-voter group.

The installed `test_recovery` cases separately rotate the five hosts
through the seed and both learner roles. Python reopens A for the guarded
changes and B and C for the next election. The archive is already offline.
The disposable group records another fee, retries payment 41 and reopens
all three books at 10.

## How many jobs can a slow site accumulate?

Use one `Schedule` per enrolled group and destination. Leave the interval
off for manual requests only. `Observe` samples the desired cut on the
owner's monotonic clock. Pass the published index to copy existing images
or the applied index to request a local save when the voter falls behind.
A stable offset spreads the checks across the interval.

The owner can run one job and keep one newer requested index. A retry
keeps the original job's deadline and minimum cut. Exponential backoff
uses a separate random stream and stops at the configured ceiling.
Expiry asks the owner to stop waiting. Finish or fence the work before
releasing its ticket. On restart recover the job and confirmation records,
then start a new clock with one overdue check.

`raft_backup_schedule` holds a job through three more intervals. It
retries the first job once and finds one newer request at index 5.
Only a verified receipt advances coverage. A late ticket from the old
owner cannot finish a new attempt.

## Which copies could leave the archive?

The worker never starts deletion on a timer. `PreviewExpiry` reads one
operator inventory. It reports the job, covered position and every reason
to keep it. A candidate has no reason left. Review at most 16,384 receipts
at once. An incomplete or damaged inventory stops the review.

Use a UTC review time in milliseconds since the Unix epoch. Keep the
highest verified position in each of the last 24 hours, 14 days and eight
weeks by default. Include the current partial window. Days start at
midnight and weeks start on Monday. A repeated cut counts once. The job
name breaks ties. The latest verified position at this destination stays
protected even with all three counts at zero. Add operator holds and
active restores by job name. Missing protected jobs require investigation.

`Removal` covers one named job on an offline directory destination. Give
the maintenance owner the original receipt, preview digest and reference
to the operator's approval. Keep the recovery key with the recovery owner.

1. Fence other writers and operators. Freeze the hold and restore lists.
   Stop the gateway and close every reader and publisher. The maintenance
   owner locks the private inventory and site directories. Keep this
   offline window in force across any restart.
2. Recompute the preview. Check the selected and latest manifest digests
   and the length of every part in the latest copy. Schedule full restore
   drills separately. Only the recovery reader can check the application.
3. Sync `expire-<job>` in the inventory. `Step` fences old uploads with a
   permanent `retired` directory and moves the receipt to `expired-<job>`.
   The next step removes the manifest. Each remaining step removes one
   numbered part. Sync the parent after each removal.
4. On failure reopen with the same decision and check each name again.
   A changed preview or hold stops removal. Keep the site offline for
   review. Never reuse the job name or remove the retirement records.

`raft_expiry` checks both sides of a Monday boundary. `raft_removal`
interrupts every step, holds a restore reader open and replaces a part
with a link. The latest copy must still give 9. An abandoned upload has
no receipt to review here. Leave it alone until the owner can prove the
publisher has stopped, the grace period passed and the manifest is absent
at its exact key. A directory listing cannot establish those facts.

## Which upload counts?

Keep a private operator directory per source instance and destination
outside the failed site. `Inventory::Confirm` reads every part from the
destination and asks the application to check its state and saved results.
After both checks, sync one receipt for the job. A second confirmation of
the same plan returns the original confirmation time.

`Inventory::Latest` compares cuts within that one enrollment. A late
upload at 2 leaves coverage at 3. A damaged receipt stops the scan.
Keep the selected receipt and the key reference in independent recovery
records. If the named object is missing, check the loss before choosing
an older recovery point.

The version 2 `QKBR` record names the protocol, destination, instance,
job, group, format and recovery key reference. The instance and job
identify the manifest at `v1/<instance>/<job>/manifest`. The record
includes the same cut as the manifest, capture time, confirmation time,
image length and SHA3-512 digest of the protected manifest. The final
SHA3-512 checksum covers the receipt body, including its version. The operator protects this directory from
unauthorized changes and rollback.
