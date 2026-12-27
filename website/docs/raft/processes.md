---
sidebar_label: Run three processes
description: Follow a Raft request from one process to another through the local example launcher.
---

# Who told B to save Steve?

A asks B to save a sale. The message says it came from A. How does B
know who sent it?

Run the shop in [C](../api/c.md#three-voters-in-separate-processes),
[C++](../tutorials/first-replica.md#three-voters-in-separate-processes),
[Java](../java/first-order.md#three-voters-in-separate-processes),
[Python](./python.md#three-voters-in-separate-processes)
or [Rust](./rust.md#three-voters-in-separate-processes).
Each voter runs in its own process on one machine. Each owns a log, a
clock and a copy of the sign. They all go down if the machine loses power.

## Follow one packet

The [launcher][launcher] creates a fresh directory and two private pipes
for each voter. It starts the same command three times, adding `a`, `b`
or `c` and the path to that voter's directory. The pipes carry binary
messages on standard input and output. Send diagnostics to standard error.

1. A writes a request to B on A's output pipe. The request names its
   destination and carries a call number and the Raft packet.
2. The launcher knows A by the pipe it read. It replaces the destination
   with A's name and forwards the request to B's input pipe.
3. B checks A's name against the sender inside the packet. The driver
   checks the group, destination, term and log. B saves the entry before
   answering.
4. The reply takes the same path back. A matches B and the call number.
   A late answer to a finished call has no effect.

This example trusts the launcher and the three local processes. It opens
no ports. Keep the pipes private. For separate machines, use a transport
that authenticates each peer against the roster. Require TLS 1.3 with
`X25519MLKEM768` or `SecP384r1MLKEM1024` and check the negotiated group
before sending data. Follow the [transport requirements][policy] on
every connection.

## Why keep the leader running?

A can commit with B's reply. B still needs to learn that the entry
committed. C may need both the entry and the commit. Keep serving
messages after reporting the local name. The launcher stops all three
voters once it has a report from each. It prints the names in voter order.

A failed process or a 30-second timeout ends the run. The launcher
removes the temporary logs. For a repeatable power cut and restart,
[lose the leader on a virtual clock](../java/lost-leader.md). To keep
a directory between runs, [reopen a voter](../java/restart.md).

[launcher]: https://github.com/bringhurst/quorumkit/blob/master/api/python/examples/cluster.py
[policy]: https://github.com/bringhurst/quorumkit/blob/master/AGENTS.md#require-hybrid-post-quantum-cryptography
