---
sidebar_label: Run three processes
description: Follow a Raft request from A to B over TLS. See who can send it and when B can reply.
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

The [launcher][launcher] makes a key and a certificate for each voter.
It gives each process four arguments: a name (`a`, `b` or `c`), a log
directory, a TLS directory and a run file. The voters talk directly
over loopback. You can run a different language at each address.

1. A opens a connection to B's address. Each checks the other's certificate
   against its roster. Both check the [TLS group][policy] before sending data.
2. A sends a request. The transport checks the group, sender and destination.
   B takes A's name from the connection and checks it against the Raft packet.
3. B checks the term and log. It saves the entry and applies any commands
   it knows have committed. A failed application stops B before it can reply.
4. The reply travels back on the same connection. A checks the group, both
   names and the call number. A late answer to a finished call has no effect.

The launcher can read all the temporary keys. Use these keys only for this
run. On separate hosts, generate each key on its own host.

## Connect a voter over TLS

Build the SDK with both `QUORUMKIT_BUILD_BRAFT_COMPAT=ON` and
`QUORUMKIT_BUILD_TRANSPORT=ON`. [Enroll each peer](../how-to/build-and-test.md#connect-two-peers-over-tls)
under its Raft name. Keep the keys separate from the log. The roster
says which peer owns a key. Raft decides who can vote.

In C++, call `peer.Connect(keys, std::chrono::milliseconds(500))` after
`Create` or `Reopen`. Run `peer.Step()` in the owner loop. It waits for
one exchange or the next timer. Pass a shorter wait to check for other
work. A step can apply several commands. Throw from `apply` or `restore`
to stop the voter and drop the reply. Scope exit closes the listener.

In Java, build with `./gradlew build -Ptransport=true`. Pass
`Transport.tls(keys, Duration.ofMillis(500))` to `Raft.transport`.
The replica runs the driver on its own thread. A second thread owns
the TLS listener. Closing the replica releases both.

In Python, use `peer.connect(keys, timeout_ms=500)` and `peer.step()`
inside the `with` block. In Rust, call `peer.connect(keys, timeout)?` and
`peer.step(wait)?` with `Duration` values. The timeout covers an exchange.
The wait sets how long the owner can spend waiting for work.

In C, drain recovery through `QUORUMKIT_RAFT_PEER_EMPTY` and call
`quorumkit_raft_peer_connect` before the first event. On each turn:

1. Pass the current monotonic time and your wait limit in milliseconds
   to `quorumkit_raft_peer_wait`. The voter also checks its own deadline.
2. Read the clock again and call `quorumkit_raft_peer_step`.
3. Call `quorumkit_raft_peer_next` through `QUORUMKIT_RAFT_PEER_EMPTY`.
   Apply each update before asking for the next one. On failure, close
   the voter immediately. Drain proposals and snapshots the same way.

The voter keeps the tickets, sends packets and matches replies. A missing
route or dropped connection ends that call. Raft can try again. Keep
stepping while other voters catch up. Run the [two-voter test][tls] to
see B restart after A commits a sale with C offline.

## Give B a vote

Start with A as the only voter. Enroll A and B in both TLS directories
before opening the listeners. Each listener reads its roster at open.
Start B with `Peer::JoinAsLearner` in C++ or
`quorumkit_raft_peer_join_as_learner` in C. Give B its own directory
and the same application as A. Reopen that directory after a restart.

On A, use the term from `GetStatus()` once `leader_ready` is true:

1. Start `ReadMembership(term)`. Call `CheckMembership(read)` after
   each step until it returns the [applied voters](../reference/reads.md#who-can-vote-now).
   Save that view with the approval. A new read replaces the old read.
2. Call `AddVoter("b", approved)`. A checks the group, term, configuration
   index and voters in the same event that reserves the change. B catches
   up before A writes the [joint list](./changing-voters.md).
3. Keep stepping both voters. `CheckChange(change)` returns a receipt
   once A applies the final list. Save its group, term and index before
   starting another change. A now needs B to commit a sale.
4. Get a fresh approval and call `RemoveVoter("b", approved)`. Keep B
   running until A returns the receipt. The joint entry needs both votes.
   Now A can commit the next sale on its own.

In C use `quorumkit_raft_peer_read_membership`, `check_membership`,
`add_voter`, `remove_voter` and `check_change` with the same prefix.
Drain each event. Copy the view's names and arrays before starting
another read. `PENDING` means the owner needs to keep driving Raft.

`Busy` means earlier work has to finish. `StaleMembership` calls for a
new read and approval. A timeout leaves the change running. After a
timeout, a lost receipt or `OutcomeUnknown`, check the current leader's
membership before deciding what to do. A later leader can finish a joint
change. A learner can also time out before the joint entry reaches disk.

Follow the [two listeners][tls] through `Resize`. Try the same steps
in [Python](./python.md#add-a-fourth-voter) or [Rust](./rust.md#give-b-a-vote).
In Java, use `Raft.joinAsLearner()` for B and [read the voters](../java/membership.md)
through `Leadership`. The replica threads drive Raft during the wait.

## Which entry removed B?

In the [five-process test][grow], A sells *Steve* alone. It adds B, C,
D and E one at a time. Each learner copies the first sale. A needs three
votes for *Shirley*. Wait for all five cashiers to see both sales.

A now removes E, D, C and B in that order. Removing B still needs both
A and B for the joint entry at index 18. A can commit the final entry
at 19 on its own. Check that the receipt names 19. Stop all five cashiers
and reopen A's log in a different language. Can A take another order?
The [log check][records] looks for both voter lists on disk, the new
leader's opening entry at 20 and Ada's order at 21.

## Why keep the leader running?

A can commit with B's reply. B still needs to learn that the entry
committed. C may need both the entry and the commit. Keep serving
messages after reporting the local name. When the launcher has all three
names, it removes the run file. The voters close their listeners and exit.
The launcher checks each exit status and prints the names in voter order.

A failed process or a 30-second timeout ends the run. The launcher
removes the temporary logs. For a repeatable power cut and restart,
[lose the leader on a virtual clock](../java/lost-leader.md). To keep
a directory between runs, [reopen a voter](../java/restart.md).

[launcher]: https://github.com/bringhurst/quorumkit/blob/master/api/python/examples/voters.py
[grow]: https://github.com/bringhurst/quorumkit/blob/master/tests/interop/raft/grow.py
[records]: https://github.com/bringhurst/quorumkit/blob/master/tests/interop/raft/records.py
[tls]: https://github.com/bringhurst/quorumkit/blob/master/tests/cpp/raft/link.cpp
[policy]: https://github.com/bringhurst/quorumkit/blob/master/AGENTS.md#require-hybrid-post-quantum-cryptography
