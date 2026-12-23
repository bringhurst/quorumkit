# braft compatibility

The adapter targets stock braft replicas with local segment logs, term and
vote files, and local snapshots. The adapter also supports braft's shared
LevelDB term and vote store. Test the exact braft build used in your deployment.

| Surface | Coverage |
| --- | --- |
| Term and vote | Read and write the length-prefixed `raft_meta` file or a row in a shared LevelDB store. |
| Log | Read, repair, and write braft segments and `log_meta`. Check MurmurHash3 and CRC32C. |
| Snapshots | Read and write manifests. Capture, fetch, install, and reopen published snapshots. |
| Raft RPC | Serve pre-vote, vote, append, install snapshot, and leadership transfer over brpc. |
| File RPC | Serve braft snapshot reads by reader ID. |
| CLI | Serve `get_leader`, `snapshot`, `transfer_leader`, `add_peer`, `remove_peer`, and `change_peers` when the host enables them. |
| Membership | Catch up learners. Commit joint and final voter lists. Finish a committed joint change after restart. |

Use the deployed peer ID spelling throughout the group. The transport accepts
`host:port:index` and `host:port:index:0`. Routing and storage keep the full
peer ID. Do not mix the two spellings for the same replica. Mixed-engine
tests run with the braft leader lease disabled. The host sets the network
access policy. The peer IDs in an RPC are claims made by the sender.

On a log mismatch, a QuorumKit follower reports the conflicting term
and its first available index in optional append reply field 1001. If
the previous index falls before the follower's snapshot, the same field
names the snapshot's term and index. The leader checks that position in
its log and retries from the next entry. Only a successful append can
confirm the match.

Stock peers ignore field 1001. QuorumKit leaders use the stock last log
index and ordinary backtracking when a reply has no usable hint.

`QUORUMKIT_BUILD_BRAFT_CPP_SHIM` builds the `StateMachine` and `Iterator`
callbacks against the selected braft headers. The callback library needs no
braft binary. Each apply call presents one committed data entry. A failed
apply stops the replica. With `braft/util.h`, state machines can use
`braft::AsyncClosureGuard` to finish a successful apply on a brpc bthread.
If a state machine calls `set_error_and_rollback(1)`, it leaves the
failed entry's completion to the node, even if it called `done()`.

`on_start_following` runs before applying entries from the new leader.
`on_stop_following` runs on leader loss, term change, or shutdown.

The shim implements `braft::add_service()` to register Raft and file RPCs on
a caller-owned server. Use a fixed port on a private network. The shim
checks that the address claimed by the Raft sender matches the source IP.
The CLI service is off. `NodeOptions::disable_cli` only affects a node
on a listener that serves CLI requests.

Use `quorumkit::braft::AttachNodeServices()` from `quorumkit/braft/node_services.hpp`
to set Raft and file authorization, outgoing credentials, and a separate CLI
policy. Set incoming credentials in `brpc::ServerOptions` before starting the
listener. An empty CLI policy keeps the service off. Set `disable_cli` to
exclude a node from CLI routing even when the listener serves other nodes.

`QuorumKit::BraftNode` is the target for an application using the selected
`braft::Node` headers. Link it without libbraft. It covers
opening and closing a node, applying tasks, reporting node status, reading
local applied data, adding and removing voters, replacing the voter list,
and transferring leadership. A state machine that rebuilds its own files
on open can implement `quorumkit::braft::NodeStartup` from
`quorumkit/braft/node_startup.hpp`. The shim calls `PrepareApplication`
with the Raft store locked, before loading a snapshot or applying entries.
Return an error to stop open. At shutdown the state machine's `on_shutdown`
runs before the Raft store is unlocked. The shutdown closure runs after
the unlock.

`Configuration::parse_from` reads a
comma-separated list of peers. Streaming a `Configuration` prints the
list in peer order. Close the nodes before destroying their server.
Run blocking node methods outside the replica callbacks.
Leader status includes the pending log range and peer replication progress.
Peers in the current voter list are stable followers. Other replication targets
are unstable followers. `applying_index` reports the entry being applied
and clears when apply returns. `consecutive_error_times` counts failed
append and snapshot RPCs. A well-formed append reply clears the count.
`last_rpc_send_timestamp` uses braft's monotonic clock and records the send
time of the latest current-term append reply, including a log mismatch.
It is zero before the first such reply. Snapshot replies do not change it.

`reset_election_timeout_ms` changes the local election and heartbeat timers
without starting an election. The one-argument form keeps the sum of the
election timeout and clock drift. The two-argument form ignores invalid
timing. `vote` changes a follower's election timing within the same budget
and schedules one pre-vote. The campaign still needs votes from a quorum.
Set `raft_election_heartbeat_factor` and `raft_max_election_delay_ms` before
opening nodes. The shim reads them on open and when setting election timing.
The factor must be at least two. The delay can be zero to turn off jitter.
Keep these settings consistent across voters. Set `raft_enable_leader_lease=false` on every peer in the group. The Node
shim refuses to open with the flag on. The vote codec reads and writes the
optional disruption and lease fields. The transfer codec preserves
`old_leader_stepped_down`. These fields do not change election decisions.
The target covers part of the braft C++ ABI.

A zero `NodeOptions::catchup_timeout_ms` uses the current election timeout
when setting a catch-up deadline. The shim renews the deadline if each
lagging learner has answered a replication request sent within the current
election timeout. `NodeOptions::catchup_margin` sets how many entries
an added voter can lag before the leader writes the joint entry. The stock
default is 1000. A zero margin requires a match at the tip. The leader
requires a confirmed match at or after its snapshot index in all cases.
The log must drain before writing the joint entry. Commit still requires
both majorities.

`raft_max_segment_size` sets the log segment rotation threshold.
`raft_max_entries_size` limits the total entries outstanding per follower.
`raft_max_parallel_append_entries_rpc_num` limits outstanding data append
requests per follower and defaults to one. Heartbeats and snapshot offers
wait for outstanding appends to finish. A stock follower's successful
reply confirms its request's last entry even if another reply is still
in flight. An older reply cannot move the match index backward.

`raft_max_body_size` ends the batch after an entry brings the attachment
size to the target or above it. It does not limit a single entry. The
adapter's 64 MiB payload limit still applies. These flags must be positive.
The Node shim reads them when it opens.

`enter_readonly_mode` and `leave_readonly_mode` change a local setting. A
follower reports it in heartbeat replies. The leader stops sending new data
to that follower after entries already accepted. Heartbeats, snapshots, and
configuration entries continue in log order. The leader rejects new data
with `EREADONLY` when it is read-only or a voter list lacks a writable
majority. Both voter lists count during a joint change. The setting clears
when a node reopens.

The target includes the `braft::cli` clients for snapshots, leadership
transfer, and voter changes. The clients use `CliOptions` for brpc timeouts
and retries. They query the given voters for the leader before routing a
voter change or transfer. For authenticated calls use
`quorumkit::braft::CliClient` from `QuorumKit::BraftRpc` with a caller-owned
brpc channel. `braft::cli::reset_peer` and `CliClient::ResetVoters` contact
the named stock replica directly. The reset RPC sends no retries or backup
requests. Use this operation to recover from lost quorum only after fencing
the old quorum. A lost reply leaves the outcome unknown. Check the target
before retrying.

An installation built with `QUORUMKIT_BUILD_BRAFT_CPP_SHIM=ON` exposes
`find_package(QuorumKit CONFIG REQUIRED COMPONENTS BraftNode)`. Keep the
braft headers used to build the shim on the include search path, or set
`QUORUMKIT_STOCK_BRAFT_INCLUDE` to their include directory. The package
checks `raft.h`, `cli.h`, `configuration.h`, and `storage.h` against the
build headers. It checks `snapshot_throttle.h` when the build uses it.
Use the same versions of the other braft headers, brpc, and protobuf.

With `file_system_adaptor.h`, the shim links the POSIX file and directory
helpers, including `braft::default_file_system()`. Its file sync uses the
same durability calls as the adapter's local storage. You can pass the
stock POSIX adaptor through `NodeOptions::snapshot_file_system_adaptor`.
The shim uses its usual local storage path and rejects custom adaptors.
The package also links the buffered sequential read and write base classes
for callers that use those helpers directly.

With `file_reader.h` and `macros.h`, the shim also links
`braft::LocalDirReader`. It opens a snapshot through its filesystem
adaptor and reads one file at a time. Finish one file before switching
to another. A read that overlaps an active read returns `EAGAIN`.
The reader closes the current file and snapshot when it is destroyed.
This class reads files for callers. It does not register a wire reader.

With `file_service.h`, `util.h`, and the stock file service schema,
callers can register `braft::FileReader` objects with `file_service_add`.
Attach `braft::file_service()` to a separate caller-owned brpc server
with `brpc::SERVER_DOESNT_OWN_SERVICE`. Give that listener its own access
policy. Removing a reader stops new calls through its ID. Reads already
in progress finish with their reference to the reader. The service
supports the stock `raft_file_check_hole` flag for sparse replies.
Do not attach this service to a listener that already serves the Raft
snapshot file endpoint. Each service manages its own reader IDs.

With `remote_file_copier.h` and the stock file service schema, the shim
links `braft::RemoteFileCopier`. It reads from a `remote://` URI into an
`IOBuf` or a file opened through the caller's adaptor. File copies keep
sparse offsets and sync and close the destination before success. A failed
file copy can leave a partial destination. Use a staging path before
publishing the result. The copier and its destination buffer must live
until the session joins. Canceling a session stops its local work and
cancels the current RPC. A remote read may still be running.

With `protobuf_file.h`, callers can use `braft::ProtoBufFile` with the default
or a custom file adaptor. The file stores a four-byte big-endian length and
a serialized protobuf message. A synced POSIX save syncs the file and its
parent directory. Custom adaptors handle durability through their file sync
and rename methods. Serialize saves to the same path.

Set `QUORUMKIT_BRAFT_PROTO_DIR` to the source directory containing the
`braft/*.proto` files used to build the selected headers. The shim can then
capture and restore through the braft snapshot callbacks. Use the same
protobuf compiler and library as the application. The runtime writes the
snapshot position and voter lists. The application adds local payload files
and their metadata through the writer. Finish using the writer before
running the save closure. The replica worker waits for that closure before
it can apply more entries or stop. A save callback must not wait for other
work on the same replica.

After a successful load, the Node calls `on_configuration_committed`
with the stable voters and index from the image. This also applies when
reopening a registered snapshot store. A joint image or a failed load
does not issue this callback.

The Node reads `raft_do_snapshot_min_index_gap` on open. Manual and
periodic capture use the gap between the applied index and the latest
snapshot index. A manual call returns success without invoking the save
callback when the gap is smaller than the flag. The default is one.

With `snapshot.h`, `protobuf_file.h`, and the matching storage and file
service schemas, the shim also links `braft::LocalSnapshotMetaTable`.
The table syncs local saves and uses the stock unframed protobuf format
for remote manifests. It omits file source markers from remote manifests.
`braft::LocalSnapshot` describes the remote file list and metadata. Its
path is empty. The replica owns snapshot publication and file access.

Set `NodeOptions::snapshot_throttle` to share one throttle across nodes.
The shim takes a reference during open. A refused task slot delays the
transfer. The sender holds its slot through the install RPC. The receiver
holds its slot through the download. Set
`raft_enable_throttle_when_install_snapshot=false` before opening nodes to
skip the byte budget. Task slots still apply. When the byte budget runs out,
the downloader retries using the throttle's retry interval. Manifests do
not count toward the byte budget. `braft::ThroughputSnapshotThrottle`
shares credit by time slice and caps concurrent follower downloads.
`raft_minimal_throttle_threshold_mb` sets a throughput floor in MiB per
second. `raft_max_install_snapshot_tasks_num` sets the follower task limit.
A registered store receives the throttle through `set_snapshot_throttle`
before `init()`. A store that serves its own copy URI can use the same
byte budget on its file service. Implement this hook when using the
throttle with a registered store.

With local storage, set `NodeOptions::filter_before_copy_remote` to reuse
files from the latest published snapshot. The downloader links a regular file when both manifests
list the same name and application checksum. It fetches the file from the
sender if it cannot reuse it. Use checksums that identify the full file
contents. Keep published files read-only and copy them before writing.

With `log_entry.h` and `configuration_manager.h`, this build also links
`braft::LogEntry`, its configuration record codec, and
`braft::ConfigurationManager`. The package checks both build headers.
The configuration history is a helper for braft callers. Raft decisions
use the replica's configuration from the log.

Pass a custom `LogStorage` with `NodeOptions::log_storage` in this build.
The shim ignores `log_uri` when given a store. It closes an owned store
before the `Node::shutdown` completion runs. Set `node_owns_log_storage`
to false to keep ownership. Keep a borrowed store alive until the Node
has shut down and joined. You can also register a factory with
`braft::log_storage_extension()` and name it in `log_uri`.
Keep the registered prototype alive for the life of the process. The shim
reserves the replica route and locks the metadata and snapshot directories
before calling `new_instance`.

Create and sync the term and vote and snapshot directories before open.
The log store manages its own files and their locks. It must sync its
writes before indicating success. Keep its files outside the metadata and
snapshot directories. A failed truncate or short append stops the replica.

For a registered `log_uri`, `braft::gc_raft_data` calls the store's
`gc_instance` with the URI parameter. The shim first locks the local
stores. It removes snapshots and term and vote state after the log store
reports success. The log store owns locking and syncing its removal. It
must allow a retry if a later removal step fails.

The static `create` and `destroy` calls on `braft::LogStorage`,
`braft::RaftMetaStorage`, and `braft::SnapshotStorage` support registered
stores. `create` returns the store from `new_instance`. The caller owns
it and calls `init`. `destroy` calls `gc_instance` and returns its status.
The registered store owns locking and durability. Registering a snapshot
store for direct use does not change the Node snapshot path.

With braft log entry support enabled, `braft::LogStorage::create` and
`destroy` accept `local://` for the segment log. `init` opens the directory and loads its configurations into the
caller's manager. Append and truncate calls sync before returning success.
After an I/O error, close the log and reopen it before retrying. Close the
log before calling `destroy`. Use `reset` only when the log can be discarded.

With `braft/log.h`, an offline log tool can use `braft::Segment::load`
and `get` to inspect one segment. Stop the replica first. The reader
checks the record checksums and leaves the file alone, including a
short final record in an open segment. It does not implement segment
writes.

With braft snapshot protos enabled, `braft::SnapshotStorage::create` and
`destroy` accept `local://` for local reads and writes. A writer owns a
private directory until close. List every payload file and close it before
closing the writer. Readers keep their snapshot directories from being
pruned.

Use `copy_from` or `start_to_copy_from` to fetch a `remote://` snapshot from
a server you trust. Keep the source reader open through the copy. The
factory stages the files and syncs them before publication. It rejects a
copy older than the current snapshot. Use `set_filter_before_copy_remote`
to reuse immutable files with matching application checksums. For an
asynchronous copy, call `join` before checking status. Close the copier
and any reader it returns before closing the store. `cancel` stops the
transfer if publication has not started.

Set a byte budget for standalone copies with `set_snapshot_throttle`.
Each copy uses the policy in place when it starts. The copy waits for
credit at the throttle's retry interval. The throttle flag for snapshot
installs also controls the byte budget here. Standalone callers manage
the number of concurrent copies.

With the stock file copier headers and schemas, `start_to_copy_from`
returns a `braft::LocalSnapshotCopier`. After `join`, close any reader
returned by `get_reader` separately from the copier. The role variant
of the header can also construct an idle copier with its `bool`
constructor. The local store still rejects metadata-only copies.

With `snapshot.h` and the file service schemas, `local://` returns a
`braft::LocalSnapshotStorage`. Its `create` returns a
`braft::LocalSnapshotWriter` with the stock layout. `add_file` takes a
relative payload name with no empty, `.` or `..` components. The root
metadata file and its temporary names are reserved. `sync` writes the
file metadata into the staging directory. Close syncs the payload and
publishes the image. Open and copy return a `braft::LocalSnapshotReader`
with the stock layout. The reader keeps its
directory pinned until close. To serve a snapshot, register the server
with `braft::add_service` or `AttachNodeServices`. Set its address with
`set_server_addr` before opening the reader. The reader's
`generate_uri_for_copy` registers a file reader on that service. Close
the snapshot reader to remove its URI. Keep the service running while
copies use the URI. The file RPC uses the server's authorization policy.

The factory uses POSIX storage. Custom filesystems and manifest-only
witness copies are unsupported.

`braft::RaftMetaStorage::create` and `destroy` also accept `local://`.
Create and sync the parent directory before opening the store. `init`
locks the metadata directory and starts at term one if there is no vote
file. All group keys address the same pair. A failed write requires closing
and reopening the store. Close the store before calling `destroy`.

With LevelDB enabled, the metadata factory also accepts `local-merged://`.
Keys select separate rows. The first read of a missing row writes term one
and an empty vote. Each opened row has one owner. Close its owner before
calling `destroy` to delete the row. Other rows can stay open.

The factory also accepts `local-mixed://merged_path=<db>&&single_path=<dir>`.
Use one group key per flat directory. A read copies the higher term to the
other store. In the same term, a vote fills an empty copy. Different votes
in the same term fail the read. Writes sync the flat copy before updating
the row. Close the owners before destroying the flat directory and its row.

Use `local://` URIs for the local log, term and vote file, and snapshots.
Leave `snapshot_uri` empty to turn snapshots off. A common parent with
`log`, `raft_meta`, and `snapshot` is created on first open. For any other
layout, create and sync the storage directories before opening the node.
Keep each directory outside the others.

Register a custom term and vote store through `braft::meta_storage_extension()`
and name it in `raft_meta_uri`. The Node shim opens the log before calling
`new_instance`. It then calls `init` and uses the key `group_id + "_" + peer index`
for reads and writes. The store must sync the term and vote together before
returning success. A failed write stops the replica. Keep the registered
prototype alive for the life of the process. The custom store owns its
files and their locks. Keep them outside the local log and snapshot
directories. Create and sync those directories before opening the node.

`braft::bootstrap` can open the same registered metadata URI. It uses
`_0` because `BootstrapOptions` has no group or peer. When the row has
term zero, bootstrap tries to write term one with no vote and returns
`-1` without adding a log entry. Retry with the same empty log and
snapshot directories after checking the row. With a nonzero term,
bootstrap leaves the row alone and writes the configuration in that
term. A bootstrap snapshot uses term one.

For a registered `snapshot_uri`, `braft::gc_raft_data` passes the URI
parameter to the store's `gc_instance`. The shim holds the local store
locks and calls it after any registered log removal. If the registered
store returns an error, the local directories and term and vote state
stay in place. The registered store owns locking and syncing its removal.
After it succeeds, the shim removes abandoned downloads and the empty
`.snapshot-stage` directory before removing the other local stores.
Files with other names in the download directory stay in place and make
removal fail. Retry with the replica still stopped if any step fails.

For a registered `raft_meta_uri`, `braft::gc_raft_data` passes the URI
parameter and `GCOptions::vgid` to the store's `gc_instance` after removing
and syncing the local log and snapshot directories. Stop the replica
before removal. The store owns locking, checking the key, and syncing the
removal. If the metadata operation fails, retry removal on the stopped
replica. The local directories may already be gone.

The shim builds `braft::gc_raft_data` when `raft.h` declares it. The call
removes a stopped replica's local stores. Close the node and all snapshot
readers before calling it. Prevent the replica from
starting until removal finishes. The shim locks the directories before
removing them and syncs their parents. Retry after an error with the replica
still stopped.

For merged and mixed metadata, pass the existing database URI and set `vgid`
to the stock row key `group_id + "_" + decimal peer index`. The shim removes
that row after removing the local stores. The database directory and other
rows stay in place. Stop all braft processes using that database before
removal. Other QuorumKit nodes can keep using their own rows.

`braft::bootstrap` prepares an empty replica with an initial voter list.
It accepts local log, term and vote, and snapshot URIs. When the custom
log adapter is built, it also accepts a registered `log_uri`. The custom
log must start at index one with no entries. Create and sync any separate
storage directories before bootstrap.

With shared metadata enabled, bootstrap accepts `local-merged://` and
`local-mixed://`. It uses the `_0` row, like stock braft. A missing pair
starts at term one with no vote. An existing zero pair is advanced to
term one and bootstrap returns `-1` without adding a log entry. Retry
on the same empty log. Nonzero terms and votes survive and the initial
configuration uses the current term. Other rows stay in place.

With a nonzero `last_log_index` bootstrap calls the snapshot save callback
for the application state at that index. It needs the snapshot bridge for
this mode. Use it only before the group starts. Every replica must start
with the same voters and state. The shim refuses nonempty log and snapshot
stores. A log with only its initial `log_meta` at index one is empty.
If bootstrap fails after publishing a snapshot or adding entries, keep
the replica offline and use new empty stores before retrying.

Bootstrap also accepts a `snapshot_uri` registered through
`braft::snapshot_storage_extension()`. Create and sync the local log and
metadata directories first. The store owns its files and locks. Keep them
outside the other stores. An empty store returns no reader from `open`.
The save callback receives the store's own writer. The store must discard
a writer with an error and sync a successful snapshot before `close`
returns. The shim compacts the log only after `close` succeeds.

The Node shim also opens a registered `snapshot_uri` in the snapshot
bridge build. Use a local log and create the separate log and metadata
directories before open. The shim creates a download directory alongside
the log by appending `.snapshot-stage` to the log directory name. Keep the
registered store separate from this directory and from the other stores.

For a live node, report an empty store by setting `errno` to `ENODATA`
when `open` returns no reader. Return only durable and complete images.
The shim downloads an incoming snapshot with its normal source checks.
It copies the verified files into the store's private writer directory and
registers them with `braft::LocalFileMeta`. The store syncs the image,
metadata, and directory changes on close. The shim then reconciles the
log and loads the image through the store's own reader.

For a registered store with a custom `snapshot_file_system_adaptor`, use
headers with `braft::FileSystemAdaptor`. The store must implement
`set_file_system_adaptor` and accept the adaptor before `init`. The shim
opens each destination through the adaptor and passes the file metadata.
It writes, syncs, and closes the files before closing the writer. The
separate download directory uses POSIX. With `braft::LocalDirReader`
headers, the shim can serve a registered reader that returns no copy URI.
It opens the image and its files through the adaptor and serves them on
the node's file listener. It keeps the storage reader open through the
transfer. A store that returns a copy URI serves its own files.

For outgoing offers, the reader returns a `remote://` URI at the node's
Raft address and serves the manifest and files there. The registered
store owns serving, access checks, and any file read budget. The shim
keeps the reader open until the transfer finishes. Keep the prototype
alive for the life of the process and allow reader close on the RPC
completion thread.

Build with `QUORUMKIT_BUILD_BRAFT_MERGED_META=ON` to use
`local-merged://` for `raft_meta_uri`. This build needs LevelDB and its
dependencies. The Node shim uses braft's `group_id` followed by `_` and the
decimal peer index as the row key. In the live adapter, set
`FollowerOptions::merged_meta_key` to that key and use the database directory
as `StorageDirectories::raft_meta`. Create and sync the storage directories
before opening the node. Several replicas in one process can share the
database. Each row has one owner.

Stop all users of the database before changing engines. Stock braft keeps
its shared database open until process exit. Use the same database and
row when rolling back.

The Node shim also opens `local-mixed://merged_path=<db>&&single_path=<dir>`.
For the live adapter, set `StorageDirectories::merged_raft_meta` to the
database directory. Keep `raft_meta` pointed at the flat file directory.
The adapter syncs the file first and the row second. A failed write stops
the replica. On reopen the higher term wins. Within one term a vote wins
over an empty vote. Two different votes in one term stop recovery.
Keep using mixed mode after a failure so reopen can repair both copies.
Before dropping either copy, stop the replica and check that the two agree.

The adapter rejects voter lists with witnesses in configuration records and
snapshots. With witness-aware headers, the Node shim refuses a local witness
ID and `NodeOptions::witness`.

The shim returns `ENOTSUP` from `Node::reset_peers` and `EOPNOTSUPP` from
authorized `reset_peer` calls. It does not change the voter list on either
path.
Use a [separate group](./handoff.md#recover-after-quorum-loss) when you
cannot bring back a quorum.
