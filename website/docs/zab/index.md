---
slug: /zab
sidebar_label: Zab
description: Follow two page edits through Zab's broadcast phase in Lean. Check which voters saved each edit and what a printer can deliver.
---

# Zab

Zab is the atomic broadcast protocol behind Apache ZooKeeper. A primary
orders changes and sends them to the replicas. Use it when one change
depends on an earlier one. A replica must deliver the earlier change
first, even if it already has both on disk.

QuorumKit runs the broadcast phase in Lean. Start with three voters
that have synchronized their logs and delivered the same history. A is
the primary for epoch 7. C goes offline.

## Can B print Steve yet?

A asks the printers to insert page 7, then put *Steve* on it. A can send
both edits before it hears back from B. Each edit has a transaction ID
called a `zxid`. The first number names the epoch. The second counts up
from one within that epoch.

| `zxid` | Edit | Who saved it? |
| --- | --- | --- |
| `(7, 1)` | Insert page 7 | A and B |
| `(7, 2)` | Print Steve | A and B |

A gets both replies for the page. For the name, A gets two copies of
B's reply. Can A commit the name? Now give A its own reply and send
B the second commit first. What comes out of the printer?

Run [the example][printer] from the [checkout root](../how-to/build-and-test.md):

```sh
lake build QuorumKit.Zab
lake env lean --run lean/examples/zab/Printer.lean
```

```text
Commit with B twice: false
Committed: 2
Print the name first: false
Insert page 7
Print Steve
```

## Follow one edit

1. `Leader.propose` assigns the next `zxid`. A sends the proposal to
   each voter, including itself.
2. `Follower.accept` checks the primary, epoch and next counter.
   The host saves the new log before sending the acknowledgment (ACK).
3. `Leader.commit` checks the next outstanding `zxid`. A counts each
   voter once. Two matching voters make a majority. A can now send a
   COMMIT with just the `zxid`.
4. `Follower.deliver` looks up the next edit on disk. The COMMIT must
   name that edit. The example tries the name early, delivers the page
   and then tries the name again.

The [rules][rules] follow [Zab §IV, phase 3][paper]. The model uses
positive signed 64-bit IDs and consecutive counters. It stops before
counter `0xffffffff`, where [ZooKeeper starts a new election][leader].

## Which edit did B acknowledge?

A ZooKeeper proposal carries the `zxid` twice. The packet names the
edit. The transaction inside has its own `TxnHeader`. ZooKeeper's
follower reads the ID in that header. What happens if the packet says
258 and the header says 259?

[The Lean decoder][packet] rejects the proposal. `proposal_id` in the
[packet proof][packet-proof] shows that both IDs agree on every proposal
it accepts. `round_trip` covers the packet type, ID and transaction bytes.
`complete_packet` checks that encoding the result gives the original bytes.

Give the decoder one complete binary Jute `QuorumPacket` at a time.
It accepts PROPOSAL, ACK and COMMIT with a null `authinfo` list. ACK and
COMMIT have a null data buffer. A proposal needs at least the 32 bytes of
`TxnHeader`. The whole data buffer can hold up to 1,048,575 bytes.
The host checks the transaction contents and identifies the sender.

## Try the Apache packets

With Elan and JDK 25 on your path, run this from the checkout root:

```sh
cd api/java
./gradlew zookeeperInterop
```

[The Java fixture][apache] uses Apache ZooKeeper 3.10.0 to make two
`setData` proposals for `/page/7`. The first clears the page. The second
writes `Steve`, a zero byte and `月`. A third packet names the second
edit on the outside and the first on the inside. [The Lean voter test][exchange]
rejects that packet, simulates saves at B and C and delivers both edits.

Jute reads the Lean proposals, ACKs and commits. The test compares every
byte in both directions and checks what B printed. It also compares
`Leader.commit` with ZooKeeper's `QuorumMaj` for every set of replies
in groups of one to five voters. Each run adds a possible reply from a
nonmember and sends every reply twice.

CI runs the exchange through files. It starts no server and opens no
quorum connection. The Apache classes belong to the test alone.

## What does Lean check?

[The history proof][history] lets messages arrive late, twice or out of
order. `Run.durable` finds a majority of disks with the entire committed
prefix. `Run.local_order` follows the values each printer received from
`deliver`. They form a prefix of the committed edits. `Run.prefix_agreement`
then gives the same [log contract][contract] used by Raft and Paxos.

These results cover one epoch with a fixed voter list. Peers follow the
rules and can stop. The host identifies each sender and makes each save
durable. Safety needs no clock. To keep printing, the primary needs a
majority to save and reply, and the printer needs each proposal and
commit in order.

[Choosing and synchronizing a new primary](../protocols/logs.md#the-printer)
needs another argument. Restarts, client reads and connections to a
ZooKeeper server are outside this example.

[printer]: https://github.com/bringhurst/quorumkit/blob/master/lean/examples/zab/Printer.lean
[rules]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Zab/Broadcast.lean
[history]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Zab/History.lean
[packet]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Zab/Packet.lean
[apache]: https://github.com/bringhurst/quorumkit/blob/master/api/java/src/zookeeper/java/org/quorumkit/zab/Exchange.java
[exchange]: https://github.com/bringhurst/quorumkit/blob/master/tests/interop/zab/Exchange.lean
[packet-proof]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Zab/History/Packet.lean
[contract]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Specification/ReplicatedLog.lean
[paper]: https://www.cs.cornell.edu/courses/cs6452/2012sp/papers/zab-ieee.pdf
[leader]: https://github.com/apache/zookeeper/blob/release-3.10.0/zookeeper-server/src/main/java/org/apache/zookeeper/server/quorum/Leader.java
