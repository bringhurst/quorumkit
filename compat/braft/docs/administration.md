---
sidebar_label: CLI and voter changes
---

# What did “success” mean?

You're about to stop A for an upgrade, so you ask A to hand leadership
to B. A replies “success.” Who's leader?

Ask again. You just got a receipt for **starting** the transfer. B still
has to win an election. If you were expecting the same kind of receipt
you got when you added B to the group, you're in good company.

## Administrative RPCs

The CLI can do quite a bit more than ask who won. Give it its own
policy with `LiveRuntime::Options::authorize_cli`, separate from Raft
and file authorization. For a query without a peer ID, approve both
the group and the peer. Specify a peer if one listener hosts multiple
copies of the group.

Once a call is authorized, here's the exact point at which the service
can report success:

| Call | Successful reply |
| --- | --- |
| `braft.CliService.get_leader` | Last known leader. No authority to read. |
| `snapshot` (`kCaptureSnapshot`) | Stored the applied state, or already had it at that index. Requires a capture callback. |
| `transfer_leader` (`kTransferLeader`) | Named leader started the transfer. |
| `add_peer`, `remove_peer`, `change_peers` (`kAddPeer`, `kRemovePeer`, `kChangePeers`) | Named leader applied the final configuration. Reply includes old and new lists. |

Stock braft requests edit the current list. The adapter takes that list
on the driver thread and checks it in the same event. To act on an
approval from earlier in the day, use the [native driver's saved view](/docs/reference/replication#add-a-voter).

Why does adding B take so much longer than asking it to lead?
`LiveReplica::ChangeVoters()` queues the work. `Driver::ChangeVoters()`
can start once pending entries commit. B catches up, then the leader
commits the joint entry with [both majorities](/docs/explanation/changing-voters).
The new voters commit the final list. Only after local apply does the
callback report success. A removed leader steps down.

You can still call `CancelVoterCatchup()` before the joint write. After
that, another leader can finish the change. If the call times out or
the leader stops or steps down, inspect the actual list before retrying.

## Pick a client

`QuorumKit::BraftRpc` provides `quorumkit::braft::CliClient`. Give it a caller-owned
`baidu_std` channel, group, and full peer ID. Set `brpc::ChannelOptions::auth`
before opening a protected channel. Calls block and use only that channel.
Check any reported leader against your policy before dialing it. Check
outcomes before retrying mutations.

If you already use the shim's `braft::cli` clients, they do the leader
lookup for you. They ask the given voters before transfer or membership
calls and use `CliOptions` timeouts and retries.

**Recovery only:** `braft::cli::reset_peer` and `CliClient::ResetVoters`
target a named stock replica directly, without retries or backup calls.
Fence the old quorum first. A lost reply leaves the outcome unknown.
Check the target. The shim doesn't implement server-side reset.
[Recover safely](./handoff.md#recover-after-quorum-loss).
