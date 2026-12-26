# QuorumKit for Java

Rename the Moon. Keep the old name on the receipt.
[What if Bo gets to the counter first?](../../website/docs/java/first-order.md)

```java
import org.quorumkit.machine.Codec;
import org.quorumkit.machine.StateMachine;
import org.quorumkit.machine.Transition;
import org.quorumkit.raft.Raft;

void main() throws InterruptedException {
  var moonNames =
      StateMachine.returningCustomResult(
          "Moon", Codec.utf8(), (previousName, newName) -> new Transition<>(newName, previousName));

  try (var replica = Raft.inMemory("moon").open(moonNames)) {
    // Ada takes home the old name. The astronomers see the new one.
    IO.println(replica.submit("Steve")); // Moon
    IO.println(replica.readWithQuorum()); // Steve
  }
}
```

The voter elects itself and commits its first entry before `open` returns.
`submit` waits for commit and local application. `readWithQuorum` confirms a
fresh quorum. Use `readLocal` when a stale answer is fine.

## Build and run

Use JDK 25, [Elan](https://github.com/leanprover/elan), CMake 3.24 or newer,
Ninja, a C++20 compiler, `protoc` and the protobuf development library.
On Ubuntu install `ninja-build protobuf-compiler libprotobuf-dev` alongside the
compiler and CMake. On macOS use `brew install cmake ninja protobuf`.

Save the example as `api/java/Moon.java`. From the checkout root:

```sh
cd api/java
./gradlew build
java --enable-native-access=ALL-UNNAMED -Djava.library.path=build/native \
    -cp build/libs/quorumkit-all.jar Moon.java
```

`build/libs/quorumkit.jar` contains the Java library. The `-all` jar shades
Jackson under `org.quorumkit.internal`. Both use the shared libraries in
`build/native` for replicas and simulation. A remote coordination client
runs entirely in Java.

Open `build/docs/javadoc/index.html` for the API. Start with
[StateMachine](src/main/java/org/quorumkit/machine/StateMachine.java) and
[Raft](src/main/java/org/quorumkit/raft/Raft.java).

## Can the shop move to another machine?

After `./gradlew build`, stay in `api/java`. Build the rest of the
native SDK and put the standalone JAR beside it. Move the directory
before running the [Java guide](../../website/docs/java/first-order.md).

```sh
shop=$(mktemp -d)
cmake --build build/native --parallel 4
cmake --install build/native --prefix "$shop/stage"
cp build/libs/quorumkit-all.jar "$shop/stage/"
mv "$shop/stage" "$shop/sdk"

./test-guide.sh "$shop/sdk"
```

On a host with the same platform and library dependencies, run `Moon.java`
with `-Djava.library.path="$shop/sdk/lib"` and `-cp "$shop/sdk/quorumkit-all.jar"`.
The Java bridge finds the native library beside it. Keep the matching
Lean runtime there too. The [package checks](../../website/docs/how-to/package.md)
show how to link C and C++ against the same SDK.

## Check a signed decision

[Check Ada's receipt](../../website/docs/java/verify.md) with
`org.quorumkit.bpcon.Verifier`. Install OpenSSL 3.5 or later with its
headers. Use `./gradlew build -Pbpcon=true` to include voters and the
verifier in the native bridge. Run `./test-guide.sh` to check the Moon drawing
and try the same signatures on Mars. The default build leaves out
OpenSSL. Verification then reports `UNAVAILABLE`.

[Follow A's vote](src/test/java/org/quorumkit/bpcon/VoterTest.java)
through twelve power cuts. `Voter` borrows one `Identity` for the disk
and both signing keys. Enroll an Ed25519 key and an ML-DSA-65 key per
seat. Check each name against customer orders for that drawing.
`Certificate.pack` combines the signed votes.
Pass the result to `Verifier.verify` before using the winning name.

[Give D a directory](../../website/docs/java/notebook.md) and two signing
keys with `FileIdentity`. Keep one writer per voter. Reopen the latest
disk after lunch. Stop if the disk might be stale.

## Keep an order through a crash

```java
var crashTest = Simulation.group("moon").voters("a", "b", "c").seed(42);
var catchUpTimeout = Duration.ofSeconds(2);

try (var cluster = crashTest.open(moonNames)) {
  var originalLeader = cluster.awaitLeader();
  var adaReceipt = originalLeader.submitWithPosition("Steve");
  cluster.crash(originalLeader);

  // The new leader can answer before the original voter comes back.
  var newLeader = cluster.awaitLeader();
  IO.println(newLeader.readWithQuorum()); // Steve

  var restartedPeer = cluster.restart(originalLeader.localPeer());
  restartedPeer.readAtLeast(adaReceipt.position(), catchUpTimeout);
}
```

[Try Bo's receipt first](../../website/docs/java/lost-leader.md) to see what
`readAtLeast` can tell you about yesterday's Moon.

[Simulation](src/main/java/org/quorumkit/raft/Simulation.java) runs the same replica,
packet codecs and native driver on one platform thread. Each blocking call
advances virtual time. Repeat the seed and calls to replay the packet schedule.
[SimulationTest](src/test/java/org/quorumkit/raft/SimulationTest.java) covers lost
leaders, partitions, stale terms, snapshot transfer and membership changes.

## Ask for the current name

For a live shop, [keep two doors open](../../website/docs/java/doors.md).
`sign.createClient` runs a peer on its own thread. Call `client.read()`
from a platform or virtual thread. `client.write(value)` waits for a
receipt. If the answer gets lost, `WriteUnknownException` means the write
can still finish. Close the client before releasing its store. Use
`sign.reopenClient` to start it again.

How can Bo finish Ada's write? [Read the sign twice](../../website/docs/java/sign.md).
For one door, a read can finish in the call that starts it.

```java
import org.quorumkit.abd.Abd;
import org.quorumkit.abd.Store;
import org.quorumkit.machine.Codec;

class Sign {
  public static void main(String[] args) throws Exception {
    var sign = Abd.singleWriter("door", 1, 0);
    try (var peer = sign.create(0, Store.inMemory(), "Moon", Codec.utf8())) {
      var receipt = peer.beginWrite("Steve").written().orElseThrow();
      var answer = peer.beginRead().read().orElseThrow();
      System.out.println(receipt.tag().equals(answer.tag()));
      System.out.println(answer.value());
    }
  }
}
```

For [two writers](../../website/docs/java/writers.md), create a separate
register with `Abd.multiWriter("shop-sign", 3)`. Each writer asks a
majority before reserving a counter. A peer number breaks a tie.
Keep one live copy of each peer and its disk.

With several doors, keep the request number in `step.started()`. Send
each `step.outgoing()` packet to its destination. Call `receive` there
with the authenticated sender. Keep serving the other doors while a
local call waits. On timeout, `retry()` repeats the same request. Only
`step.read()` and `step.written()` can give you the answer.

Use a separate [store](src/main/java/org/quorumkit/abd/Store.java) for
each peer. Save one complete generation before returning. A failed save
stops the handle. Call `reopen` with the same group, original initial
bytes and encoding after checking that the disk survived. An interrupted
write can still take effect. A second `beginWrite` creates a new order.

For a local disk give [FileStore](src/main/java/org/quorumkit/abd/FileStore.java)
a private, existing directory. The store holds a file lock. Close the
register first. This example reopens door zero after the first start.

```java
try (var store = new org.quorumkit.abd.FileStore(directory);
    var door = sign.reopen(0, store, "Moon", Codec.utf8())) {
  System.out.println(door.status().local());
}
```

Use a file system with working locks, atomic rename and directory sync.
Keep the lock file in place. Stop the peer if its latest image is lost.
A copy of the directory could reserve the same number on a second host.

## Race two names for one drawing

[Give Ada and Bo a turn](../../website/docs/java/fast.md) with
`org.quorumkit.paxos.fast.FastPaxos`. Open a fast round with three
promises on five voters. Each customer sends a name to all five.
Four matching votes pick a winner. Lose every reply and start a
classic round with three cashiers. Which customer gets a receipt?

## Pass one name around a ring

Try the [one-slot drawing](../../website/docs/java/ring.md). Open a
`org.quorumkit.paxos.ring.Unicast` group. Give A, B and C one disk each.
A sends a vote to B. B announces the winner. Drop that announcement and
let C try another path. A vote saved at B can decide both ballots.

## Try the same sale on Paxos

[Run two cashiers](../../website/docs/java/cashiers.md) on separate platform
threads. Open each with `group.createClient`. Use `group.reopenClient`
after a restart. `client.submit(order)` returns the applied result.
`client.readWithQuorum()` waits for a fresh marker. Pass a `Duration`
to either call to set the time available. Both allow five seconds by
default. Save the original order for a retry after `OutcomeUnknownException`.

[Ask for the balance](../../website/docs/java/balance.md) while the old
leader is cut off. `beginReadBarrier()` marks a new slot. Keep its
`startedRead()` ticket. Wait for `readThrough(ticket)` to return the
state through that marker. A local read can lag during a partition.

Give [two tills](../../website/docs/java/two-tills.md) the same
`org.quorumkit.machine.StateMachine`. Each keeps its own total.

Now [lose the receipt](../../website/docs/java/lost-receipt.md). Let two
Paxos peers write down Steve, then crash the proposer before it hears
the second vote.

Start with [Paxos.majority](src/main/java/org/quorumkit/paxos/Paxos.java)
or choose separate prepare and accept counts. To name the voters that
must answer, [pull the plug on a column](../../website/docs/java/grid.md).
`VotingSets` and `Paxos` both implement `PaxosGroup`. Each works with a
managed client, a step driver or a simulation.

Give each voter an empty private directory. Pass `Journal.directory(path)`
to `group.create` to save the peer's identity. After a crash, call
`group.reopen` with the same directory. A missing publication stops
recovery. Java and C++ take the same writer lock from open through close.
Never give a second machine a copy of the peer identity.

Use `Journal.memory()` for a simulation. A custom [Journal.Storage](src/main/java/org/quorumkit/paxos/Journal.java)
receives each new batch and the position to publish. A takeover can
write a promise and reissue earlier votes in one call. Finish both
saves before sending a packet or applying an order.

What if the process died just after renaming the file? Both the Paxos
and ABD stores sync the directory on recovery. A failed sync stops the
peer before it can answer from a name that might disappear on reboot.

The [Paxos peer](src/main/java/org/quorumkit/paxos/Replica.java) runs on
one platform thread. Choose when to call `prepare` and `retry`. Deliver
each `Step.outgoing()` packet to `receive` with the authenticated sender.
A prepared leader can `submit` several commands. Match the slot and order
number in `Step.applied()` before handing over a receipt. `readLocal()`
shows the last state this peer has applied. It can lag the other peers.
A follower can call `catchUp(source)` after restart. Only a leader answers.
Deliver the replies and ask again after each gap or checkpoint. `retry()`
repeats a lost checkpoint page request.

Membership stays fixed. A full log replays up to 65,536 slots from
the initial state. A promise or vote appends one batch. A checkpoint
or a full segment starts a new base. [Follow a vote through a power cut](../../website/docs/paxos/power.md).

For a new group, [save the till](../../website/docs/java/checkpoint.md)
with `group.withCheckpoints("till/1")` and `machine.snapshotsWith(codec)`.
`replica.saveCheckpoint()` saves the state and receipts through the
last applied slot. A takeover collects the remaining votes in pages of
up to 256. It copies the greatest checkpoint in the prepare quorum and
replays the suffix. Keep the same encoding on every peer. Finish reads
before closing the slots with their tickets.

## Run a Raft group

Give each peer its own data directory and an authenticated
[Transport](src/main/java/org/quorumkit/raft/Transport.java). See
[LiveGroupTest](src/test/java/org/quorumkit/raft/LiveGroupTest.java) for an in-process
example. Each replica owns one platform thread. Callers can use virtual threads.

```java
var peerConfig =
    Raft.group("moon").localPeer("a").directory(dataDirectory).transport(peerTransport);

// Bootstrap just once. Later starts recover the voter list from disk.
try (var replica = peerConfig.bootstrap("a", "b", "c").open(moonNames)) {
  serveOrders(replica);
}
```

Bootstrap once on each voter. [Reopen the store](../../website/docs/java/restart.md)
with `peerConfig.open(moonNames)`. Use a new group name for a new history.

On a fresh peer, `peerConfig.joinAsLearner().open(moonNames)` starts a
learner. Call `leadership.addVoter(learnerId, membershipTimeout)` on the
leader. A [Leadership](src/main/java/org/quorumkit/raft/Leadership.java) handle
belongs to one term. Close a replica to release its store.

Keep transitions deterministic and safe to replay. Pass a state codec to
`snapshotsWith` on all peers before calling `saveSnapshot`. A snapshot travels as
one packet. Size the transport and heap for the whole image.

A rejected command never entered the log. A plain `InterruptedException`
withdraws a command before admission. `InterruptedWriteException` and
`OutcomeUnknownException` mean the command could still commit. The caller
keeps its interrupt flag. Use an order ID and store the receipt in replicated
state before adding retries.

## Bring the sign to checkout

[Take an order](../../website/docs/java/checkout.md) under one deadline.
Read the sign once, keep the spelling with the order number and print the
applied receipt. The shop can send sales to a Raft or Paxos cashier.
Each checks the ticket's destination. A lost answer leaves enough on the
ticket to try again.

## Coordinate workers

Run [Tree.stateMachine()](src/main/java/org/quorumkit/coordination/Tree.java) in one
group. Expose [Coordination.serve](src/main/java/org/quorumkit/coordination/Coordination.java)
over a trusted endpoint. Authenticate callers and bind each to its session.
Call `expireIdleSessions` regularly with elapsed milliseconds. Renew idle
sessions before the timeout. A new leader allows each session a full renewal
interval.

```java
try (var shopSession = Coordination.connect(endpoint)) {
  var moonName = shopSession.node("/name", Codec.utf8());
  moonName.create("Moon");

  // A later sale must not overwrite a change we haven't seen.
  var previousName = moonName.read();
  boolean sold = moonName.compareAndSet(previousName.version(), "Steve");
}
```

Use a [transaction](../../website/docs/java/cover.md) to change related paths.
A watch shows current state and can skip intermediate changes. Locks,
elections, counters and registrations use the same tree operations.
[Hand over the printer](../../website/docs/java/printer.md) to see why the
printer itself must check every fence.

In a simulation, use `Coordination.serve(cluster, sessionIdleTimeout)`.
The service and its local sessions share the voters' clock. If a test wraps
the service to lose a reply, pass `cluster::nowMillis` to
`Coordination.connect` as its second argument.

## Observe the shop with OpenTelemetry

How long did Ada wait for her receipt? Time `submit` on the caller's
thread. The same command can run again during recovery. A span inside the
state machine would count that replay as another sale.

Copy [ShopTelemetry](examples/org/quorumkit/shop/ShopTelemetry.java) into
your application and pass it your `OpenTelemetry` instance. Here
`moonNames` is the machine from the first example.

```java
var shop = new ShopTelemetry(telemetry);

try (var replica = Raft.inMemory("moon").open(moonNames);
    var gauges = shop.observe(ShopTelemetry.Peer.COUNTER, replica::status)) {
  var receipt = shop.trace("shop.sell", () -> replica.submit("Steve"));
  IO.println(receipt); // Moon
}
```

The metrics reader calls `replica.status()` once per collection. The term,
leader flag, apply lag and snapshot index come from that one observation.
Closing `gauges` unregisters the callback before the replica stops.

To follow an election in Geneva MDM, plot `ExampleApplication.QuorumKit.RaftTerm`.
Replace `ExampleApplication` with your service name. The shop has two
aliases, `counter` and `printer`. Assign one per peer, even when two
groups each call their local voter `a`. A second registration under a
live alias fails. Closing one leaves the other and the meter running.
A collection already underway can finish with the last copy it took.

Split the chart by `Peer` to see when each replica learns the new term. The
[C++ example](../cpp/examples/observability/README.md#plot-one-line-per-peer)
uses the same gauge names.

For a Paxos client, use `shop.observeInbox(ShopTelemetry.Peer.COUNTER, client::inbox)`.
Plot `ExampleApplication.QuorumKit.QueueDepth` by `Queue`. The peer
keeps room for recovery traffic when the slot queue fills. Read
[what happens to C's prepare](../cpp/examples/observability/README.md#can-c-get-a-promise).

For coordination, pass `shop.traceExchanges(endpoint)` to
`Coordination.connect`. Each exchange runs in the caller's trace. Use
fixed operation names. Keep order IDs, commands, replies and exception
messages out of telemetry. A failed span means the caller saw a failure.
The order may still commit.

The client jars have no OpenTelemetry dependency. The
[example tests](src/test/java/org/quorumkit/shop/ShopTelemetryTest.java)
collect spans and metrics in memory. Run them from `api/java/` with
`./gradlew test --tests org.quorumkit.shop.ShopTelemetryTest`.

### Did the shop sell two names?

Ada waits 250 ms for a receipt. She leaves after the cashier takes the
order. She tries again with the same ticket and gets the receipt in
50 ms. Count two calls, one `Unknown` and one `Success`. The till charges
one dollar. A packet retry inside the first call adds no sample.

Use [CheckoutMetrics](examples/org/quorumkit/shop/CheckoutMetrics.java)
with the sign, orders and printer from [checkout](../../website/docs/java/checkout.md).
The shop owns the meter and clients. The adapters borrow them.

```java
var metrics = new CheckoutMetrics(telemetry);
var checkout = new Checkout(metrics.sign(sign), metrics.orders(orders), printer::printOnce);
```

Both instruments use `ExampleApplication.QuorumKit.` followed by the name
below. Collect totals over the life of the meter provider. Reopening a
peer keeps the totals. Starting a new process starts a new series.

| Name | Instrument | Unit | Sample |
| --- | --- | --- | --- |
| `Calls` | Counter | `{call}` | Add one when the adapter returns or throws. |
| `CallDuration` | Histogram | `s` | Elapsed time from entry through that same result, including queueing and internal retries. |

Split by `Protocol`, `Operation` and `Outcome`. ABD has `Read` and `Write`.
Call `metrics.write(sign, name, time)` to count a sign change. Raft and
Paxos have `Read` and `Submit`. Use `metrics.balance(leader, time)` to
check the till after losing a receipt. Each read asks a quorum. Six
pairs and six outcomes give at most 36 series per instrument across all
groups. The [tests](src/test/java/org/quorumkit/shop/CheckoutMetricsTest.java)
check the labels, counts and elapsed seconds with a clock the shop controls.
Follow [the same thirteen calls in C++](../cpp/examples/observability/README.md#did-ada-pay-twice).
Both readers check the same rows, including the two missing replies.

- `Success` means the caller got a result. A till can answer “out of credit.”
- `Refused` covers a busy queue, a Raft rejection or a Paxos limit.
- `Timeout` and `Interrupted` end a read or stop a write before admission.
- `Unknown` means a write can still take effect. This includes an
  interruption after admission and a lost disk reply.
- `Failed` covers other errors such as a call on a closed client.

### Did B write the vote twice?

The transport drops B's reply. A asks for the same vote again.
[HostMetrics](examples/org/quorumkit/shop/HostMetrics.java) counts both
replies and one vote save at B. Use `batch.packet(bytes, queued)` for
each offer. Call `batch.save(data.length, () -> disk.save(next, data))`
around one journal write. Pass each finished batch to the reporter once.
It calls `record` off the owner thread. A full batch drops samples.
The host keeps processing packets and saves.

Run `./gradlew test --tests org.quorumkit.shop.HostMetricsTest`.
[Follow the bytes in both shops](../cpp/examples/observability/README.md#did-b-write-the-vote-twice)
through the retry, a disk error and a stalled exporter.

How much of a one-second deadline did Ada spend at the till? Run
`./gradlew test --tests org.quorumkit.shop.CheckoutDelayTest`.
[Follow three attempts](../cpp/examples/observability/README.md#where-did-adas-second-go)
through one call. The sale leaves 250 ms for the printer. Ada can
retry the print with the same ticket.

## Check a change

After `./gradlew build`, run `./test-guide.sh` to check the programs in the
[Java guide](../../website/docs/java/first-order.md) against the standalone jar.

`./gradlew check` runs the JUnit tests and seeded simulations. It checks
Javadoc and runs Error Prone, the Checker Framework nullness checker,
SpotBugs and Spotless. It also inspects the standalone jar and reruns the
tree tests against that jar.

`./gradlew spotlessApply` formats the sources and Java examples in this
README, the guide and Javadoc.
Import each class or static member by name. Spotless rejects wildcard imports
in both source files and examples.

Use `///` Markdown Javadoc. Start with what the caller can count on.
Explain what each argument controls, what comes back and how the call can
fail. For a write, say whether a retry can repeat it. `./gradlew javadoc` runs
all DocLint checks and treats warnings as errors. Open
`build/docs/javadoc/index.html` and follow the links as a caller would.

Change dependency versions in [the catalog](gradle/libs.versions.toml).
