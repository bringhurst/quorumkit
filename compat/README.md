# Does the other end speak braft?

The other end might be a voter on the network. It might also be a disk
full of files written by a voter you just stopped. If you're replacing
one voter at a time, you'll meet both on your first day.

The [braft adapter](braft/docs/index.md) understands both. Start by
[opening a copy](braft/docs/handoff.md) and see if the old binary can
read it again after QuorumKit writes to it. If you're designing your own
protocol, start with the [native driver](../website/docs/reference/library.md).
