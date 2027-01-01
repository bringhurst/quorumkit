---
sidebar_label: Run three processes
description: Follow a Raft request from A to B over TLS. See who can send it and when B can reply.
---

# Who told B to save Steve?

A asks B to correct file 1042 at the National Goose Registry. The
packet says to replace Dave with Steve. It also says it came from A.
Which part of that can B check before it opens the packet?

Run three voters in [C](../api/c.md#three-voters-in-separate-processes),
[C++](../tutorials/first-replica.md#three-voters-in-separate-processes),
[Java](../java/correction.md#three-voters-in-separate-processes),
[Python](./python.md#three-voters-in-separate-processes)
or [Rust](./rust.md#three-voters-in-separate-processes).
Each voter runs in its own process on one machine. Each owns a log, a
clock and a copy of the sign. They all go down if the machine loses power.

## Follow one packet

Each guide shows how to make three keys and start the voters. Give each
process four arguments: a name (`a`, `b` or `c`), a log directory, a TLS
directory and the `running` file. The voters talk directly over loopback.
You can run a different language at each address.

1. A opens a connection to B's address. Each checks the other's certificate
   against its roster. Both check the [TLS group][policy] before sending data.
2. A sends a request. The transport checks the group, sender and destination.
   B takes A's name from the connection and checks it against the Raft packet.
3. B checks the term and log. It saves the entry and applies any commands
   it knows have committed. A failed application stops B before it can reply.
4. The reply travels back on the same connection. A checks the group, both
   names and the call number. A late answer to a finished call has no effect.

With your own transport in C, call `quorumkit_raft_peer_deliver` on B.
Drain `quorumkit_raft_peer_next` through `EMPTY`. After a successful
drain, call `quorumkit_raft_peer_take_reply` once and copy the bytes
before the next event. A failed callback stops the drain. Close B and
leave the caller to time out. The built-in TLS transport follows the
same order.

The three processes run under one account with access to all three keys.
Use these keys only for this run. On separate hosts, generate each key
on its own host.

## Connect a voter over TLS

Build the SDK with both `QUORUMKIT_BUILD_RAFT_PEER=ON` and
`QUORUMKIT_BUILD_TRANSPORT=ON`. [Enroll each peer](../how-to/build-and-test.md#connect-two-peers-over-tls)
under its Raft name. Keep the keys separate from the log. The roster
says which peer owns a key. Raft decides who can vote.

In C++, call `peer.Connect(keys, std::chrono::milliseconds(500))` after
`Create` or `Reopen`. Run `peer.Step()` in the owner loop. It waits for
one exchange or the next timer. Pass a shorter wait to check for other
work. A step can apply several commands. An exception in application or
restore stops the voter and drops the reply. Scope exit closes the listener.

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
see B restart after A commits a change with C offline.

## Did Alice pay twice?

Alice books a $3 inspection for Steve. She sends request 41 to A and
hangs up. Can she try again?

Give the call one deadline. Start the clock before queueing. Include
the disk write, the wait for a majority and the application callback.
The voter keeps running when Alice stops waiting.

* If Alice cancels before A takes the command, A leaves the log alone.
  She can try again.
* After admission, A may already have charged her. A lost reply, a
  deadline or a change of term can leave the outcome unknown. Keep
  the same request ID and command on a retry.

Save the result under the caller and request ID when applying the
charge. Keep it across restart and include it in snapshots. Keep IDs
unique for the life of that table. Reject a different command under
an old ID. The [fee book][writes] has one caller and one price. Alice
pays $3 for each of requests 41 and 42. She repeats 41 after a restart.
The reply gives her the original total of $3. The book still shows $6.

| SDK | Queue and start | Get the reply |
| --- | --- | --- |
| C | `quorumkit_raft_peer_queue_write`, then `quorumkit_raft_peer_start_write` | Drain through `EMPTY`. On `quorumkit_raft_peer_check_write` success, pair the saved result with the returned group, term and index. |
| C++ | `QueueWrite`, then `StartWrite` | `CheckWrite` looks up the saved result at that entry. |
| Java | `leader.submitWithPosition` takes a `Duration` | The call waits for application and returns `Applied`. [Interrupt the caller](../java/lost-leader.md#move-the-crash-one-line-up) to stop waiting. |
| Python | Enter `with peer.queue_write(...) as write`, then call `peer.start_write(write)` | `peer.check_write(write, saved)` passes the position to `saved`. |
| Rust | `queue_write`, then `start_write` | `check_write` passes the state and position to the lookup. The result can borrow from the state. |

On an embedded peer, the host owns the queue. Limit its size and run
these steps on the peer's thread. Use an absolute deadline in monotonic
milliseconds in C, C++ and Python. Rust uses `Instant`.

Keep driving the voter while the check says `PENDING` or gives no answer.
Match the proposal's term, index and bytes at application. The [next
leader][handoffs] can replace a proposal with its own opening entry at
the same index.

To stop waiting from another thread, call `quorumkit_raft_write_cancel`
in C, `Write::Cancel` in C++ or `write.cancel()` in Python and Rust.
A confirmed answer stays final. In C, close the write with
`quorumkit_raft_write_close` after all calls on it return. In Python,
keep the block open until then.

## Which command did B finish?

B has two appointments to replay. It puts Steve on the board. The
application fails while adding Shirley. The log can contain both names.
What goes in B's failure report?

Record the error, the group and the position of the last update that
finished. Here that position belongs to Steve. The term and index come
from his entry, even if B replayed it in a later term.

| SDK | Read the report after a disk or application error |
| --- | --- |
| C | Call `quorumkit_raft_peer_progress` before close. Copy `group` and `last_update`. |
| C++ | Call `peer.Progress()` on the owner thread after catching the exception. |
| Java | Read `replica.group()` and `replica.lastUpdate()`. |
| Python | Read `peer.progress` on the thread that entered the `with` block. |
| Rust | Read `peer.progress()` before dropping the peer. |

Each open starts with no update. C reports term and index zero in that
case. A successful snapshot restore counts. No-ops and voter changes
skip the application. In C, asking for the next effect confirms the
previous update. If application fails, record progress and close the
voter without asking for another effect.

[Stop a fee book during replay](./last-update.md) to compare the
snapshot, driver cursor and last successful update in one view.

Keep the log intact. Reopen with a fresh application. Shirley's entry
may already have committed. Check her [saved result](./client-history.md)
before retrying.

## Give B a vote

Start with A as the only voter. Enroll A and B in both TLS directories
before opening the listeners. Each listener reads its roster at open.
Start B with `Peer::JoinAsLearner` in C++ or
`quorumkit_raft_peer_open` with `QUORUMKIT_RAFT_JOIN_AS_LEARNER` in C. Give B its own directory
and the same application as A. Reopen that directory after a restart.

On A, use the term from `GetStatus()` once `leader_ready` is true:

1. Start `ReadMembership(term)`. Call `CheckMembership(read)` after
   each step until it returns the [applied voters](../reference/reads.md#who-can-vote-now).
   Save that view with the approval. A new read replaces the old read.
2. Call `AddVoter("b", approved)`. A checks the group, term, configuration
   index and voters in the same event that reserves the change. B catches
   up before A writes the [joint list](./changing-voters.md).
3. Keep stepping both voters. Once A applies the final list,
   `CheckChange(change)` returns its group and log position. Save the
   group, term and index before starting another change. A now needs B
   to commit a correction.
4. Get a fresh approval and call `RemoveVoter("b", approved)`. Keep B
   running until A confirms the removal. The joint entry needs both votes.
   Now A can commit the next correction on its own.

In C use `quorumkit_raft_peer_read_membership`, `check_membership`,
`add_voter`, `remove_voter` and `check_change` with the same prefix.
Drain each event. Copy the view's names and arrays before starting
another read. `PENDING` means the owner needs to keep driving Raft.

`Busy` means earlier work has to finish. `StaleMembership` calls for a
new read and approval. A timeout leaves the change running. After a
timeout, a lost reply or `OutcomeUnknown`, check the current leader's
membership before deciding what to do. A later leader can finish a joint
change. A learner can also time out before the joint entry reaches disk.

Follow the [two listeners][tls] through `Resize`. Try the same steps
in [Python](./python.md#add-a-fourth-voter) or [Rust](./rust.md#give-b-a-vote).
In Java, use `Raft.joinAsLearner()` for B and [read the voters](../java/membership.md)
through `Leadership`. The replica threads drive Raft during the wait.

## Who won the election?

The front desk (A) is closing for the night. Ask the north office (B)
to take over. B must have a vote. A waits for B to catch up before
asking it to campaign. While the handoff is in progress, A refuses new
charges.

| Language | Start the handoff | Check the result |
| --- | --- | --- |
| C | `quorumkit_raft_peer_transfer` | Call `quorumkit_raft_peer_inspect` and `quorumkit_raft_peer_leadership` in the same turn. |
| C++ | `TransferTo` | Read `GetStatus()`. |
| Java | `Leadership.transferTo` | The call waits for A to hear from B in a later term. |
| Python | `transfer_to` | Read `status`. |
| Rust | `transfer_to` | Read `status()`. |

Drive the embedded peer until the term increases and `known_leader`
names B. The `transferring` flag can clear if the attempt times out.
[Drop the request][handoffs] that asks B to campaign. A keeps sending
heartbeats. The flag clears and A still leads in the original term.
Check both the term and the name before taking A offline. Keep enough
voters running for a majority. With just A and B, both have to stay up.

If A wins again tomorrow, it must refuse a charge approved in its first
term. Follow [two handoffs][handoffs] and the next proposal.

## Which entry removed B?

The [five-process test][grow] keeps a board with the name of the next
goose due for inspection. A puts up *Steve* before any other voter joins.
As B, C, D and E join in turn, each learner copies that first entry.
By the time Shirley is due, A needs three votes to put her name up.

D gets a vote at index 8. Can a second operator add E using the earlier
list of A, B and C? Each language reports stale membership. In Java,
catch `StaleMembershipException` and read the list again. The [log check][records]
looks for the joint entry at 9 with all four current voters and E. The
refused change must leave that position free.

Once all five boards show Shirley, A removes E, D, C and B in that order.
The joint entry at index 18 still needs B's vote. A can commit the final
entry at 19 on its own. Which index should `CheckChange` return?

Look for 19. Stop all five voters. Give each SDK its own copy of A's
log, key and last reply. Start one reader at a time. Each reader
[waits for application](../reference/reads.md#has-the-south-office-applied-alices-correction)
through the group, term and index in the reply. The appointment book
must still say `SteveShirley` before A adds Gus.

The [log check][records] looks for both voter lists on disk, the new
leader's opening entry at 20 and Gus at 21. Each SDK takes a turn as
the original leader. That gives us 25 writer and reader pairs.

## Where does replay start after a snapshot?

A new learner may need the whole snapshot in one packet. Keep the
encoded application state at or below 64 MiB. The native peer leaves
space in its 68 MiB packet for the route and both voter lists. This
limit applies even when A is the only voter. If the state is too large,
A refuses the save and keeps the previous image and log. Check the
encoded size before trying again.

For a state one byte over the limit, C returns
`QUORUMKIT_RAFT_PEER_SNAPSHOT_TOO_LARGE`. Report `state.size` and
`QUORUMKIT_RAFT_MAX_SNAPSHOT_BYTES` together. C++ throws
`std::length_error`, Java throws `RejectedException`, Python raises
`ValueError` and Rust returns `PeerError::SnapshotTooLarge`. All four
messages give the byte counts:

```text
Snapshot state: 67108865 bytes, limit 67108864
```

The native leader offers one snapshot at a time. Two 64 MiB images
with their headers exceed the transport's 128 MiB send budget. The
leader takes a slot before reading the image. After a failure it gives
the next waiting peer a turn. Ordinary appends to other voters can
continue. Set a deadline on every call so a silent peer releases its
slot. Several groups sharing one transport still share its byte budget.

A saves a snapshot at index 20, then adds Gus. The snapshot holds
`SteveShirley` and the voter list with A alone. A can now drop the log
through index 20. The first entry left on disk is Gus at 21.

Each of the 25 pairs runs again with this shorter log. The reader
restores the snapshot, elects A and waits for index 21 to apply.
It must see `SteveShirleyGus`. The [disk reader][records] checks the
snapshot bytes, the first log index and both entries in the new file:
Gus and the opening entry from the next election.

## When can A send another image?

A sends a 64 MiB snapshot to B and loses the reply. How soon can the
ferry get its turn? Give A a burst of 68 MiB. Refill it at 8 MiB per
second. A first offer can spend almost the entire burst. The second
needs about 7.5 seconds to earn the missing 60 MiB.

Set the rate once after opening a voter with a snapshot reader. These
are the calls the [five writers][grow] use. Each open starts with pacing
off. An invalid rate or a second setting leaves the first one alone.

| Host | Set the outbound rate |
| --- | --- |
| C | `quorumkit_raft_peer_pace_snapshot_transfers(peer, 8 << 20, 68 << 20)` |
| C++ | `peer.PaceSnapshotTransfers({8 << 20, 68 << 20})` |
| Java | `replica.paceSnapshotTransfers(new SnapshotPool.Rate(8 << 20, 68 << 20))` |
| Python | `peer.pace_snapshot_transfers(raft.SnapshotRate(8 << 20, 68 << 20))` |
| Rust | `peer.pace_snapshot_transfers(SnapshotRate { bytes_per_second: 8 << 20, burst_bytes: 68 << 20 })?` |

Each sender starts with a full burst. Use positive byte counts and
allow room for the largest legal image and route. A checks the packet
size before reading the image. The method, route, term and complete
image all count. The first waiting peer keeps its turn until the packet
fits. A heartbeat or another replication pass checks again. A failed
send costs the same as a successful one.

This sets the pace of whole offers on one voter. The transport controls
how fast each packet travels. Leave time for both waits in the learner
budget. Account for other groups on the same link and keep the
[local staging rate](./freeze.md#keep-the-slot-with-the-bytes) separate.

### Can two districts send at once?

A sends the north district's book to B. The link stalls. The same
process also leads the south district. Give the two leaders one slot
for outgoing snapshots. Which district gets the next slot if B's
reply gets lost?

In C++, attach the same pool on each voter's thread before the first
offer. This example allows one job, 204 MiB of packet and image data,
two packet copies and a 500 ms turn. The last field selects the clock.
Use `false` for live voters. Use `true` only when every owner shares
one virtual millisecond clock.

```cpp
const quorumkit::raft::TransferPool pool({1, 204 << 20, 2, 500, false});
north.ShareSnapshotTransfers(pool);
south.ShareSnapshotTransfers(pool);
```

Reserve one image read and the full packet length for each copy. Count
the native packet and the `Peer::Request` in this example. Keep that
request alive while the transport borrows its bytes. Include extra
copies in the limit if the transport makes any. Give incoming packets,
application state, scratch space and ordinary Raft traffic separate
allowances. The pool counts payload bytes. Measure process memory
separately.

For Python voters running on this thread, attach each voter inside the
pool's `with` block. The voters keep using the pool after the block
ends. Keep the `raft.Request` with the transport until it releases the
packet. A saved reference can keep the slot busy after a timeout.

```python
with raft.TransferPool(
    jobs=1, memory_bytes=204 << 20, packet_copies=2, turn_ms=500
) as pool:
    north.share_snapshot_transfers(pool)
    south.share_snapshot_transfers(pool)
```

In Java, use `org.quorumkit.raft.TransferPool` with at least six packet
copies. Count both bridge frames, the outgoing array, the TLS queue,
the native call buffer and the socket write. Use one clock for all
replicas on a pool. The first attachment selects live time or the
simulation timeline.

```java
try (var pool = new TransferPool(1, 476L << 20, 6, Duration.ofMillis(500))) {
  north.shareSnapshotTransfers(pool);
  south.shareSnapshotTransfers(pool);
}
```

A custom Java transport must complete every send after releasing the
packet, including on failure and close. A replica can give up on a
reply before that happens. An unfinished send still costs a slot.

In Rust, `TransferPool::new` takes `TransferLimits`. Use `jobs: 1`,
`memory_bytes: 204 << 20`, `packet_copies: 2`,
`turn: Duration::from_millis(500)` and `shared_origin: None` for the
same live profile. Call `share_snapshot_transfers(&pool)` on each
voter. Move the whole `Request` to the transport and drop it after
the last use of the packet. For a shared virtual clock, pass the same
start instant to both voters and set `shared_origin: Some(start)`.

In C, call `quorumkit_raft_transfer_pool_open` and
`quorumkit_raft_peer_share_snapshot_transfers`. Close the pool handle
after attaching both voters. On `SEND`, call
`quorumkit_raft_peer_hold_transfer` with the ticket before advancing
the cursor. `EMPTY` means the packet needs no slot. On `OK`, keep the
hold with your copies and call `quorumkit_raft_transfer_hold_close`
when the last copy goes away. On failure discard the packet and
complete the failed call after draining the event.

The slot stays busy through call completion and the last packet copy,
even after voter close. South can then send before north retries. Up
to 4,096 waiting voters get a place in line. Each checks again on its
next replication pass. A quiet voter loses its place after a turn with
space available. Allow time for a heartbeat and the owner's other work.
A refused offer spends no rate credit and reads no image.

### Can B take another image?

Use a second pool for incoming stages. A sender can wait for a voter
in the same process. Sharing its last slot with the receiver could
leave both waiting forever. The first voter to attach sets the pool's
direction. Attaching in the other direction fails.

Attach after recovery and before taking requests from the network.
Call `quorumkit_raft_peer_share_snapshot_installs(peer, pool)` in C
or `peer.ShareSnapshotInstalls(pool)` in C++. In Python call
`peer.share_snapshot_installs(pool)`. Rust takes a shared reference
in `peer.share_snapshot_installs(&pool)?`. In Java configure
`group.snapshotInstalls(pool)` before `open`. The owner checks the
pool before creating a directory or binding the listener. Keep the
pool open through each call to `open`.

Each new installation reserves the checked image size and the configured
packet copies before making a private copy. The slot covers preparation,
publication and the log edit. Charge transport buffers, live state,
decoded candidates, reopen and disk space separately.

When no slot fits, B still saves a higher term. It refuses the new
image and leaves its log in place. A retry for a cut already covered
needs no slot. Compare `refused`, `covered`, `published` and `activated`
on the [receiving voter](#did-b-install-the-image-twice).

### Did the slot come back?

Keep the pool handle open for readings. Use `quorumkit_raft_transfer_pool_read`
in C or `pool.Read()` in C++. In Python read `pool.usage` on the
opening thread. In Rust use `pool.usage()?`. In Java use `pool.usage()`
after attaching the first voter.

One sample gives the active job count, charged bytes, both peaks since
pool creation and the number of voters waiting in line. A sample can be missing during a concurrent change.
Check again at the next reporting interval. Reading never takes a slot.

For a packet of 88 bytes with a 61-byte image and two packet copies,
expect `61 + 2 * 88 = 237` charged bytes. A timeout can leave all 237
charged while the transport still holds a copy. After the final release,
expect zero jobs, zero charged bytes and the same peaks. The two peaks
can come from different reservations. They measure the allowance, so
check process memory separately.

## Did A send it twice?

| Host | Read the sender counters |
| --- | --- |
| C | `quorumkit_raft_peer_snapshot_transfers` |
| C++ | `peer.GetSnapshotTransfers()` |
| Java | `replica.snapshotTransfers()` |
| Python | `peer.snapshot_transfers` |
| Rust | `peer.snapshot_transfers()?` |

One `encoded` packet names one destination. A rate check that defers
an offer adds one to `paced`. It creates no ticket. `outstanding` counts
issued calls waiting for the host to finish. A decoded answer adds one
to `replies`, even if Raft rejects it. A failed call or malformed answer
adds one to `no_reply`. These three counts sum to `encoded` until a
counter saturates. A stopped owner can leave calls outstanding.

Lose B's answer. If A encodes the same image again for B, count a retry.
Send it to D for the first time. That adds no retry. Changing leaders or
removing and adding a destination starts a fresh replication row. A host
can also deliver the same packet twice without asking A for a second
copy. Compare the sender counts with the [receiver's observations](#did-b-install-the-image-twice).

`request_bytes` counts every packet. `retry_bytes` counts just the
repeated offers. `peak_request_bytes` gives the size of the largest
packet. `latest` names the last encoded cut. Each open starts at zero
with no latest cut. Read the report before closing the C handle.

## Can B receive a full 64 MiB?

Give A one vote and start B as an empty learner. A saves Steve at
index 2. The transfer fixture uses `padded/1`: the five bytes of
`Steve` followed by zeros through byte 67,108,864. A adds Shirley at
index 3 before it asks B to join.

The [launcher][grow] runs each of the 25 pairs in separate processes
over TLS. B needs the whole image and the next entry. The joint entry
at 4 needs A and B. The final list at 5 gives them one vote each.
Now ask A to add Gus. Both computers must report `SteveShirleyGus`.

Count the outbound bytes on A. The image adds 66 bytes to the state.
The method, three counted names and term add 31 more. One offer costs
67,108,961 bytes. These counts cover the native packet before TLS.

After both close, the [disk reader][records] checks every byte of the
image, its checksum and the four entries above the cut. It also checks
that B kept its own identity and vote. Swap the programs and reopen
both disks. After an election both readers wait through Gus at index 6.
Each pair starts a fresh group.

## Can B use A's image?

The Registry encodes the names in order as one UTF-8 string. Every voter
uses `names/1` for this format. A service that also saves results for
retries needs to encode the request IDs, commands and results. Give that
format its own name. Change the name whenever the encoding or retry rules
change. Plan the upgrade across the whole group before any peer starts
writing new images.

| Host | Select the format when opening the voter |
| --- | --- |
| C | Set `quorumkit_raft_peer_options.snapshot_format` to `"names/1"`. Decode on `PREPARE_IMAGE` and activate on `RESTORE`. |
| C++ | Set `Peer::Options::snapshot_format` and `prepare_restore`. Return a function that installs the decoded state. |
| Java | Call `snapshotsWith("names/1", Codec.utf8())` on the state machine. |
| Python | Pass `snapshot_format="names/1"` and `prepare_restore` to `raft.Peer`. Return a function that installs the decoded state. |
| Rust | Set `StateMachine::SNAPSHOT_FORMAT` to `Some("names/1")`. Implement `snapshot` and return a new machine from `prepare_restore`. |

A voter with no reader cannot save or install an image. Use one to 256
UTF-8 bytes without NUL for each group, voter and format name. A new
learner can start with no voters. Each image names 1 to 512 current
voters and up to 512 previous voters. A voter can appear once on each
list during a change.

A checksum can pass for a book that the application cannot decode.
Decode the image into a private copy on the voter thread. Keep the live
state in place. On failure, stop the voter. A higher term it saved
before the download still stands. A successful decode lets the owner
publish the image and trim the log. On restart, the same check runs
before log repair.

In C, copy the candidate before calling `quorumkit_raft_peer_prepared`
with the ticket from `PREPARE_IMAGE`. That call ends the borrow. Continue
with `quorumkit_raft_peer_next`. On `RESTORE`, install the private state
before asking for another effect. Close on any failure. Neither preparation
nor a failed activation advances the last successful update. A new open
can restore the same generation with a new ticket.

The native file `quorumkit/image` starts with a four-byte record length.
The same record travels in a snapshot request. Integers use network byte
order. Each string and the application state start with a four-byte byte
count. Empty state is legal. Each list starts with a four-byte voter count.

1. Four bytes `QKRI`, then one version byte `1`.
2. Group and application format strings.
3. Term and last included index, eight bytes each.
4. Current and previous voter lists, then application state.
5. Four bytes of CRC-32 from zlib over the record from `QKRI` through
   the state. No bytes may follow.

Keep `identity.v1` on the local voter. A bad checksum, unknown version,
missing required image or mismatched group or format stops reopen. Keep
the original files for diagnosis. An old image may need a log prefix
that has already gone. The checksum detects accidental damage. The host
must authenticate the sender and prevent rollback. Older unversioned
images need a coordinated upgrade from a trusted copy. Stock braft uses
its own snapshot files.

## Did B install the image twice?

B loads the fee book and sends its reply. A misses the reply and sends
the same image again. Read one copy of B's receiver report. Which
counters should reach two?

| Host | Read on B |
| --- | --- |
| C | `quorumkit_raft_peer_installations(peer, &view)` before close |
| C++ | `peer.GetInstallations()` |
| Java | `replica.installations()` |
| Python | `peer.installations` |
| Rust | `peer.installations()?` |

The report counts offers after the packet, image and Raft checks.
A damaged packet never enters that count. A well-formed request from
an old leader can count as a refusal. `image_bytes` counts the whole
encoded record for each offer, including retries. It excludes the route
header and the outer count on disk.

| Observation | Offers | Covered | Validated | Published | Ready | Activated | Reopened |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Waiting for the first decoder | 1 | 0 | 0 | 0 | 0 | 0 | 0 |
| The native driver queues the restore | 1 | 0 | 1 | 1 | 1 | 0 | 0 |
| B finishes the restore | 1 | 0 | 1 | 1 | 1 | 1 | 0 |
| A repeats the offer | 2 | 1 | 1 | 1 | 1 | 1 | 0 |
| B restarts and loads the book from disk | 0 | 0 | 0 | 0 | 0 | 0 | 1 |

The second offer reaches an index B already knows is committed. B can
answer without another publication. The [delayed reply][install-retry]
uses a 300 ms exchange deadline. At 299 ms A receives the first reply.
At 300 ms the timeout wins and A needs the second offer.

If B stops during installation, check the last validated cut and the
first index before the edit. A matching term lets B keep the suffix.
A conflicting log needs a truncation after publication. The last
completed step tells Alice whether the log base moved. A failed sync
can leave the disk ahead of that step. Stop the owner, preserve the
files and [inspect the store](./voter-recovery.md#inspect-a-stopped-voter).
Check [the last application update](./last-update.md) separately.

[install-retry]: https://github.com/bringhurst/quorumkit/blob/master/api/java/src/test/java/org/quorumkit/raft/SnapshotDelayTest.java

## What if power fails before the log shrinks?

A saves the fee book through index 7. Entry 8 adds 2. Power fails after
publication and before A records first index 8. On reopen, the native
peer decodes the book and checks the log. If entry 7 has the same term
as the cut, A can keep the suffix. It advances the first index to 8.
A file that spans the cut stays in place. Another reopen leaves the
marker alone. The application still needs commit evidence before it can
apply entry 8.

A conflicting term at 7 means the suffix belongs to a different history.
A verified image lets the driver discard it. A gap before the first live
entry, an unreadable term inside the log or a failed decoder stops the
open. Keep the files for diagnosis.

[Published.finish_cut](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Snapshot/SnapshotRecovery.lean)
checks the model's suffix on both sides of the marker save. The [peer
example](https://github.com/bringhurst/quorumkit/blob/master/api/python/tests/test_peer.py)
reopens the same file twice and checks the surviving bytes.

## Can B restart after removal?

B can miss the last entry. Its disk can still say that A needs both
votes. Closing B releases the directory for a restart. Retire the
directory when B has finished serving this group for good.

1. Allow only one operator to change the voters. Keep that rule in
   force until retirement finishes. A machine that missed a later
   change cannot catch an old approval on its own.
2. Wait for the leader to confirm B's removal. Close B. Read membership
   on the leader again. Check that the group has one list, B is absent
   and no change is in progress.
3. Pass that view and B's directory to the SDK. Give a replacement a
   new peer name, key and directory.

| SDK | Retire B's directory `disk` using the fresh view `current` |
| --- | --- |
| C | `quorumkit_raft_peer_retire("b", disk, &current)` |
| C++ | `Peer::Retire("b", disk, current)` |
| Java | `Raft.group("registry").localPeer("b").directory(disk).retire(current)` |
| Python | `raft.Peer.retire("b", disk, current)` |
| Rust | `current.retire("b", disk)?` |

The [store](https://github.com/bringhurst/quorumkit/blob/master/api/cpp/src/raft/peer/store.cpp)
takes the same lock as a running voter. It checks the group and peer name.
The leader's term must reach B's saved term. The configuration index must
cover B's log and snapshot. If either check fails, get a fresh view and
inspect the disk before trying again.

Retirement renames `quorumkit/identity.v1` to `quorumkit/retired.v1` and
syncs the directory. If the reply gets lost, repeat the call. Each of the
25 [full-log restarts][grow] gives A a copy of B's disk to retire. Each
of the five snapshot writers also retires B before taking its snapshot.
The launcher checks every file and tries to reopen B. The old log and
vote stay on disk. B cannot start again.

## Why keep the leader running?

Back in the three-process example, A can commit with B's reply.
If A quits as soon as it prints Steve, B may still be waiting for news
of the commit and C may need the entry itself. That's why every voter
keeps serving until you see `a: Steve`, `b: Steve` and `c: Steve` in
any order and remove `"$registry/running"`.

The file controls shutdown. All Raft messages go over TLS.

For a repeatable power cut and restart,
[lose the leader on a virtual clock](../java/lost-leader.md). To keep
a directory between runs, [reopen a voter](../java/restart.md).

[writes]: https://github.com/bringhurst/quorumkit/blob/master/tests/c/raft/writes.c
[handoffs]: https://github.com/bringhurst/quorumkit/blob/master/tests/cpp/raft/peer.cpp
[grow]: https://github.com/bringhurst/quorumkit/blob/master/tests/interop/raft/grow.py
[records]: https://github.com/bringhurst/quorumkit/blob/master/tests/interop/raft/records.py
[tls]: https://github.com/bringhurst/quorumkit/blob/master/tests/cpp/raft/link.cpp
[policy]: https://github.com/bringhurst/quorumkit/blob/master/AGENTS.md#require-hybrid-post-quantum-cryptography
