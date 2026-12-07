# braft compatibility

The adapter targets stock braft replicas with local segment logs, term and
vote files, and local snapshots. Test the exact braft build used in your
deployment.

| Surface | Coverage |
| --- | --- |
| Term and vote | Read and write the length-prefixed `raft_meta` file. |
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

`QUORUMKIT_BUILD_BRAFT_CPP_SHIM` builds the `StateMachine` and `Iterator`
callbacks against the selected braft headers. The callback library needs no
braft binary. Each apply call presents one committed data entry. A failed
apply stops the replica.

The shim implements `braft::add_service()` to register Raft and file RPCs on
a caller-owned server. Use a fixed port on a private network. The shim
checks that the address claimed by the Raft sender matches the source IP.
The CLI service is off. The shim does not yet provide `braft::Node`.

The adapter rejects voter lists with witnesses in configuration records and
snapshots. The CLI does not serve `reset_peer`, which bypasses the normal
quorum rules.
