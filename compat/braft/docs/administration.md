---
sidebar_label: CLI and voter changes
---

# What did “success” mean?

You asked A to hand leadership to B. A replied “success.” Who's leader?

Ask again. You just got a receipt for **starting** the transfer.

## Administrative RPCs

Enable `LiveRuntime::Options::authorize_cli` separately from Raft and
file authorization. For a query without a peer ID, approve both the group
and the peer. Specify a peer if one listener hosts multiple copies of the
group.

| Call | Successful reply |
| --- | --- |
| `braft.CliService.get_leader` | Last known leader. No authority to read. |
| `snapshot` (`kCaptureSnapshot`) | Stored the applied state, or already had it at that index. Requires a capture callback. |
| `transfer_leader` (`kTransferLeader`) | Named leader started the transfer. |
| `add_peer`, `remove_peer`, `change_peers` (`kAddPeer`, `kRemovePeer`, `kChangePeers`) | Named leader applied the final configuration. Reply includes old and new lists. |

`Driver::ChangeVoters()` starts after pending entries commit.
`LiveReplica::ChangeVoters()` queues work. Its callback reports success
after local apply of the final list. New peers catch up, then the leader
commits the joint entry with [both majorities](/docs/explanation/changing-voters).
The new voters commit the final list. A removed leader steps down.

`CancelVoterCatchup()` works before the joint write. After timeout,
shutdown, or loss of leadership, inspect the actual list. Another leader
can finish the change.

## Pick a client

`QuorumKit::BraftRpc` provides `quorumkit::braft::CliClient`. Give it a caller-owned
`baidu_std` channel, group, and full peer ID. Set `brpc::ChannelOptions::auth`
before opening a protected channel. Calls block and use only that channel.
Check any reported leader against your policy before dialing it. Check
outcomes before retrying mutations.

The shim's `braft::cli` clients use `CliOptions` timeouts and retries.
They ask the given voters for a leader before transfer or membership calls.

**Recovery only:** `braft::cli::reset_peer` and `CliClient::ResetVoters`
target a named stock replica directly, without retries or backup calls.
Fence the old quorum first. A lost reply leaves the outcome unknown.
Check the target. The shim doesn't implement server-side reset.
[Recover safely](./handoff.md#recover-after-quorum-loss).
