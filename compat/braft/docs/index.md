---
slug: /
---

# braft adapter

The adapter reads braft replica directories and exchanges Raft and snapshot
RPCs over brpc. It is built separately from the library.

## Build

Install Elan, CMake 3.24 or newer, a C++20 compiler, and protobuf with `protoc`.
From the repository root run:

```sh
cmake -S . -B build -DQUORUMKIT_BUILD_BRAFT_COMPAT=ON
cmake --build build
ctest --test-dir build --output-on-failure
```

Set `QUORUMKIT_BUILD_BRPC=ON` to locate brpc through `pkg-config`. A parent
CMake project can provide the `brpc::brpc` target.

## Install

Run `cmake --install build --prefix /path/to/prefix` with `QUORUMKIT_INSTALL`
turned on. The adapter is installed when it is built. Request the component
that your application uses:

```cmake
find_package(QuorumKit CONFIG REQUIRED COMPONENTS Braft)
target_link_libraries(my_replica PRIVATE QuorumKit::Braft)
```

`Braft` provides the braft wire codecs, storage, and packet driver. It needs
protobuf. Use `BraftRpc` and `QuorumKit::BraftRpc` for `LiveRuntime` and
`LiveReplica`. The package uses your `brpc::brpc` target if you have
already loaded one. Otherwise it finds brpc through `pkg-config`. Use
the same protobuf and brpc builds that you used to build QuorumKit.

### Link an existing braft application

Build the Node shim with the braft headers and schemas from the application's
braft release. Give CMake the include directory that contains `braft/` and the
source directory that contains `braft/raft.proto`.

```sh
cmake -S . -B shim-build -DBUILD_TESTING=OFF \
  -DQUORUMKIT_INSTALL=ON \
  -DQUORUMKIT_BUILD_BRAFT_COMPAT=ON \
  -DQUORUMKIT_BUILD_BRPC=ON \
  -DQUORUMKIT_BUILD_BRAFT_CPP_SHIM=ON \
  -DQUORUMKIT_STOCK_BRAFT_INCLUDE=/path/to/braft/include \
  -DQUORUMKIT_BRAFT_PROTO_DIR=/path/to/braft/src
cmake --build shim-build
cmake --install shim-build --prefix /path/to/quorumkit
```

The install includes the source schemas, their license, and any `NOTICE`
next to the license. If the schemas are outside the braft checkout, set
`QUORUMKIT_BRAFT_LICENSE` to the license file for those schemas. Keep the
license directory when copying the installed shim.

Set `QUORUMKIT_BUILD_BRAFT_MERGED_META=ON` and make the LevelDB CMake
package available for shared or mixed term and vote storage.

Point the application build at the install prefix and set
`QUORUMKIT_STOCK_BRAFT_INCLUDE` to the matching headers. Replace the braft
link dependency in each executable that uses the shim, including local
administration tools:

```cmake
find_package(QuorumKit CONFIG REQUIRED COMPONENTS BraftNode)
target_link_libraries(my_replica PRIVATE QuorumKit::BraftNode)
```

Keep libbraft off that link line. CMake checks that the selected braft
headers match the ones used for the shim. Use matching brpc, protobuf,
and gflags builds. The shim covers the calls listed in [Coverage](./coverage.md).
Use the same replica IDs and paths and keep braft leases off across the group.
Follow the [handoff guide](./handoff.md) before changing a running group.

## Stock braft tests

With stock braft and its dependencies installed, also set
`QUORUMKIT_BUILD_BRAFT_INTEROP_TESTS=ON`. Run
`ctest --test-dir build --output-on-failure -L interop`. CI builds pinned
upstream braft and brpc for this run. It adds a stock voter after log
compaction, sends it a snapshot, transfers leadership, and checks writes
on both peers. A second case opens the same directory with braft,
QuorumKit, and braft again.

## Run a replica

`Driver` schedules elections, replication, and ordered apply. The host passes
time and delivers packets. `LiveReplica` runs the same driver on a worker.
Replicas can share a listener and worker pool. The host implements apply,
snapshot, and network authorization callbacks. A write or apply failure
stops the replica.

For a configuration entry, pass the applied record's payload to
`quorumkit::braft::DecodeConfiguration` in
`<quorumkit/braft/configuration_record.hpp>`. A joint entry has both voter
lists. The applied record names the voters at that index. The replication
view can already name a later configuration.

On Linux and macOS the worker's Raft clock counts time spent in system
suspend. Election and quorum deadlines can expire during that time.

The live worker limits queued requests by count and by the sum of waiting
RPC body and attachment bytes. Set `LiveReplica::Options::max_queued_rpc_bytes`
large enough for a replication batch and its wire headers. The queue returns
`ENOBUFS` when a packet does not fit. The limit does not cover memory in brpc
or an RPC the worker has started.

Set `LiveRuntime::Options::server` to register the services on a server you
own. Start the server after creating the runtime. Open the replicas after
the server starts. Close the replicas and runtime before destroying the
server. Close the server before clearing its registered services. This
clears the names that the runtime registered for Raft, file, and CLI calls.

Set `brpc::ServerOptions::auth` on a server you own to verify credentials
before dispatch. Set `LiveRuntime::Options::client_authenticator` to send
credentials on outgoing Raft calls and snapshot reads. The policy sees the
name the verifier set in `RpcAddress::authenticated_user`. Check that this
name can act for the claimed peer or read the requested file. Every peer
connecting to a listener that requires credentials must use the same
credential scheme. The adapter does not define a credential scheme or
provide encryption.

`ParseReplicaId` from `QuorumKit::Braft` splits the claimed ID into an
endpoint and index for use in the policy. It checks the port, index, and
replica role without resolving the host. Use the connection address or
verified credentials to check the claim.

### Replica identity and addresses

Keep the full peer ID unchanged in votes, voter lists, and wire messages.
`LiveRuntime::Options::resolve_peer` maps a group and peer ID to a list
of addresses for outgoing Raft RPCs. Use `192.0.2.1:8100` for IPv4 and
`[2001:db8::1]:8100` for IPv6. All addresses for a peer must reach the
same replica. The runtime folds duplicate numeric endpoints before choosing
an address for each request. All addresses for one ID count as one voter.
The resolver runs on the replica worker. Return addresses from a local
routing table without blocking. An empty result means there is no route.
Without a resolver, the runtime dials the endpoint in the braft peer ID.

Keep the existing IDs during address changes. The braft shim and stock
braft still use address-shaped IDs. Stock braft participants that dial the
embedded endpoint need it to remain reachable. Authorization always checks
who can send traffic for an ID. The dial address list grants no permission.

Snapshot offers carry one FileService address. Set
`DriverOptions::snapshot_address` when the endpoint in the local ID is
not the one you want to advertise. It must reach the server that owns
the snapshot reader. A receiver with a resolver checks that the address
belongs to the sender's list before fetching files. The check compares
the numeric address and port. Set `DriverOptions::authorize_snapshot_source`
for a separate FileService routing table. Without either policy, the
advertised address must match the sender's braft endpoint.

### Migrate from IPv4 to IPv6

1. Use a fixed port on a dual-stack listener such as `[::]:8100` on hosts
   that accept IPv4 on an IPv6 wildcard socket. Keep IPv4 reachable and
   keep the current peer IDs. Update authorization to accept the new
   source addresses for the same peers.
2. Set `outbound_family` to `OutboundFamily::kIPv4` while preparing the
   receivers. The replica opens new Raft and file RPCs only over IPv4. It
   can still accept and reply to incoming IPv6 RPCs. Keep advertising an
   IPv4 snapshot address during this step.
3. Add IPv6 endpoints to the resolver. After the receivers are ready,
   allow both families on the senders with `OutboundFamily::kAny`. Keep
   IPv4 routes during the rollout and for rollback. Restart one replica
   at a time when changing its listener or outbound family. Switch
   snapshot offers to IPv6 after recipients can fetch files over IPv6.
4. Use `OutboundFamily::kIPv6` when every required route works over IPv6.
   Remove IPv4 only after no stock peer, client, or snapshot reader needs
   it. To roll back the routing change, restore the IPv4 endpoints and
   snapshot addresses. The voter IDs and stores stay the same.

### Administrative RPCs

The braft CLI can discover the leader through `braft.CliService.get_leader`.
Set `LiveRuntime::Options::authorize_cli` to enable the service. This policy
is separate from the one for Raft and file traffic. Approve a query without a
peer ID at both the group and peer levels. A reply reports the replica's
last known leader. It does not grant a read lease.

Use `CliClient` from `QuorumKit::BraftRpc` to issue these calls through a
caller-owned `baidu_std` channel. Set `brpc::ChannelOptions::auth` before
opening the channel when the listener requires credentials. Construct the
client with the channel, group, and full peer ID. Calls wait for replies.
They never open another channel. Check the reported leader against your
peer policy before opening a channel to it. After a timeout on a mutation,
check the outcome before retrying.

The CLI can also take a snapshot when the policy allows `kCaptureSnapshot`
and the replica has a capture callback. Choose a peer when the listener
hosts several replicas of the group. The replica captures state at its
applied index and replies after storing the snapshot. A snapshot already at
that index needs no new write.

Allow `kTransferLeader` to let the CLI start a leadership transfer. The
request goes to the named leader. A successful reply means the transfer
started. Query the leader again to check the result.

Allow `kAddPeer`, `kRemovePeer`, or `kChangePeers` to change the voter list
through the CLI. The request goes to the named leader. Each method uses the
normal membership protocol. The reply includes the old and new lists after
the final list is applied on that replica.

`Driver::ChangeVoters()` starts a change after the outstanding log has
committed. `LiveReplica::ChangeVoters()` queues the change on the replica
worker. Its callback reports success after the replica applies the final
voter list. If the callback reports loss of leadership or shutdown, check the
voter list before retrying. A new leader may finish the change.

The leader catches up new peers, commits a joint configuration with both
quorums, and commits the final configuration. A removed leader steps down.
`CancelVoterCatchup()` can cancel before the joint record. A new leader can
finish a joint change recovered from disk.

The braft RPC driver can use the [native lease check](/docs/reference/library).
Set `voter_holdoff_ms` on all replicas before enabling `leader_lease_ms`.
Call `CheckReadLease` on the driver thread before reading local state.
Use authenticated peers and clocks that meet the native lease timing
requirements. Keep leased reads off during a mixed-engine rollout. The
`braft::Node` shim still requires `raft_enable_leader_lease=false`.

Use `Driver::ReadAppliedData()` to read the first user log entry at or
above an index that is still in the local applied log. A compacted index
returns `result_out_of_range`. If the range has no data entries, the
result is empty. This call does not establish a read lease.

Use `FollowerOptions::open_log` to open a host-owned log with braft RPCs
and the adapter's term and vote store. Set `storage_directories` and leave
its `log` path empty. The log store owns and locks its own files. It must
sync each required change before returning success. It must also sync
recovered entries before open returns. Keep the log outside the metadata
and snapshot paths.

Use `FollowerOptions::open_hard_state` for a host-owned term and vote store.
Set `storage_directories` with both metadata paths empty and leave
`merged_meta_key` unset. The store owns its files and locks. It must sync
the term and vote together before returning success. Loading metadata
must return a durable pair. A repeated vote can reuse it without a write.

The driver publishes a snapshot before compacting the log. An incoming
snapshot must advance the commit index. The driver keeps the log suffix only
when it shares the snapshot term at that index. The live worker recovers Raft
state, prepares the application, and loads the snapshot while holding the
directory lock. Recovery checks that the published snapshot lists regular
files it can open before using it to advance the log base. The application
checks the payload when it loads it. While holding the directory lock,
startup removes abandoned `stage.XXXXXX` directories from earlier runs.
The worker reserves the RPC route before recovery and accepts RPCs after
recovery. Snapshot downloads run
on separate workers. When a source returns `EAGAIN`, the download retries
the same file offset after 100 milliseconds. `install_timeout_ms` limits
the retry window for each chunk. The replica checks the term and position
again before installing the result.

An application with its own image store can set
`DriverOptions::snapshot_backend`. Give each replica a separate backend and
a separate download directory. The adapter stages files there and checks
the metadata against the Raft offer. It asks the backend to publish the
image on the replica worker, compacts the log, then asks it to load the
image. On reopen, the backend reports the durable image before log
recovery. The backend also
captures local images and opens readers for outgoing offers. Leave the
local capture, load, reader, and prune callbacks unset in this mode. The
backend owns publication, file locking, reader lifetimes, and cleanup.
Stopping a live replica cancels its outgoing snapshot calls. Join waits
for their readers to close before releasing the backend and the local
directory locks. A receiver can finish loading an image it already
published.

To serve an image outside the local file store, open `SnapshotFiles`
with its manifest and a file opener. The opener runs on transport workers.
It can give a file size and a function that fills one byte range. A stream
with no known size can report the bytes read and the end of the file
through `Payload::read_some`. A retry can read the same offset again.
Keep the image available for the reader's lifetime. The reader serves
only files named in the manifest and applies the same chunk and byte
limits as a local reader. A snapshot backend can pass the same arguments
to `LiveRuntime::ExportSnapshot()` to use the runtime's file listener.
The file service checks the runtime access policy before opening a file.
Dropping the offer's lease stops new reads. Calls already using the
opener can finish.

Set `LiveReplica::Options::snapshot_read_limit` to share a byte budget
across snapshot readers. A reader asks the budget before reading a file
chunk. It returns `EAGAIN` when no bytes are available or the budget
cannot cover an indivisible read. Set `SnapshotDownloadOptions::rate_limit`
to reserve bytes before asking the source for a chunk. The download retries
the same offset when the local budget runs out. Neither budget counts the
manifest.

`SnapshotDownloadOptions::reuse_local_files` skips the transfer of files
whose names and checksums match the latest local snapshot. Use a checksum
that identifies each file's contents. The downloader hard-links those
files into the stage and counts them toward `max_snapshot_bytes`. Keep
published files read-only.

A host can call `PruneSnapshots()` after it captures or restores a snapshot.
Hold the replica directory lock and pass the index of the active snapshot.
The helper checks that the latest published snapshot matches that index and
that each listed file can be opened. It skips directories with open
QuorumKit readers. Stop other snapshot readers before pruning.

Set `LiveReplica::Options::prune_snapshots` to run this work on a snapshot
worker after restore and after each new snapshot. The replica holds the
storage lock until pruning finishes. Use `Callbacks::prune_failed` to
report maintenance failures.

## More information

- [Coverage](./coverage.md) lists the supported formats and features.
- [Test a handoff](./handoff.md) checks the deployed build against the adapter.
- [Simulate a cluster](./simulation.md) runs the driver with virtual time.
