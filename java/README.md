# QuorumKit for Java

Rename the Moon. Keep the old name on the receipt.
[What if Bo gets to the counter first?](../website/docs/java/first-order.md)

```java
import org.quorumkit.Codec;
import org.quorumkit.Raft;
import org.quorumkit.StateMachine;
import org.quorumkit.Transition;

void main() throws InterruptedException {
  var shop =
      StateMachine.withResults(
          "Moon", Codec.utf8(), (before, name) -> new Transition<>(name, before));

  try (var moon = Raft.inMemory("moon").open(shop)) {
    IO.println(moon.submit("Steve")); // Moon
    IO.println(moon.read()); // Steve
  }
}
```

The voter elects itself and commits its first entry before `open` returns.
`submit` waits for commit and local application. `read` confirms a fresh quorum.
Use `readLocal` when a stale answer is fine.

## Build and run

Use JDK 25, [Elan](https://github.com/leanprover/elan), CMake 3.24 or newer,
Ninja, a C++20 compiler, `protoc` and the protobuf development library.
On Ubuntu install `ninja-build protobuf-compiler libprotobuf-dev` alongside the
compiler and CMake. On macOS use `brew install cmake ninja protobuf`.

Save the example as `java/Moon.java`. From the checkout root:

```sh
cd java
./gradlew build
java --enable-native-access=ALL-UNNAMED -Djava.library.path=build/native \
    -cp build/libs/quorumkit-all.jar Moon.java
```

`build/libs/quorumkit.jar` contains the Java library. The `-all` jar shades
Jackson under `org.quorumkit.internal`. Both use the shared libraries in
`build/native` for replicas and simulation. A remote coordination client
runs entirely in Java.

Open `build/docs/javadoc/index.html` for the API. Start with
[StateMachine](src/main/java/org/quorumkit/StateMachine.java) and
[Raft](src/main/java/org/quorumkit/Raft.java).

## Keep an order through a crash

```java
try (var group = Simulation.group("moon").voters("a", "b", "c").seed(42).open(shop)) {
  var first = group.awaitLeader();
  var receipt = first.submitWithPosition("Steve");
  group.crash(first);

  var next = group.awaitLeader();
  IO.println(next.read()); // Steve
  var back = group.restart(first.localPeer());
  back.readAtLeast(receipt.position(), java.time.Duration.ofSeconds(2));
}
```

[Try Bo's receipt first](../website/docs/java/lost-leader.md) to see what
`readAtLeast` can tell you about yesterday's Moon.

[Simulation](src/main/java/org/quorumkit/Simulation.java) runs the same replica,
packet codecs and native driver on one platform thread. Each blocking call
advances virtual time. Repeat the seed and calls to replay the packet schedule.
[SimulationTest](src/test/java/org/quorumkit/SimulationTest.java) covers lost
leaders, partitions, stale terms, snapshot transfer and membership changes.

## Run a group

Give each peer its own data directory and an authenticated
[Transport](src/main/java/org/quorumkit/Transport.java). See
[LiveGroupTest](src/test/java/org/quorumkit/LiveGroupTest.java) for an in-process
example. Each replica owns one platform thread. Callers can use virtual threads.

```java
var local = Raft.group("moon").localPeer("a").directory(data).transport(network);
try (var moon = local.bootstrap("a", "b", "c").open(shop)) {
  serve(moon);
}
```

Bootstrap once on each voter. [Reopen the store](../website/docs/java/restart.md)
with `local.open(shop)`. Use a new group name for a new history.

`local.join().open(shop)` starts a learner. Add it through `leader.add(peer, timeout)`
on a [Leadership](src/main/java/org/quorumkit/Leadership.java) handle. A handle
belongs to one term. Close a replica to release its store.

Keep transitions deterministic and safe to replay. Pass a state codec to
`snapshotsWith` on all peers before calling `snapshot`. A snapshot travels as
one packet. Size the transport and heap for the whole image.

A rejected command never entered the log. An interrupted wait or an
`OutcomeUnknownException` can leave a committed command. Use an order ID and
store the receipt in replicated state before adding retries.

## Coordinate workers

Run [Tree.machine()](src/main/java/org/quorumkit/coordination/Tree.java) in one
group. Expose [Coordination.serve](src/main/java/org/quorumkit/coordination/Coordination.java)
over a trusted endpoint. Authenticate callers and bind each to its session.
Call `sweep` regularly with elapsed milliseconds. Renew idle sessions before
the timeout. A new leader allows each session a full renewal interval.

```java
try (var shop = Coordination.connect(endpoint)) {
  var name = shop.node("/name", Codec.utf8());
  name.create("Moon");
  var before = name.read();
  name.compareAndSet(before.version(), "Steve");
}
```

Use a [transaction](../website/docs/java/cover.md) to change related paths.
A watch shows current state and can skip intermediate changes. Locks,
elections, counters and registrations use the same tree operations.
[Hand over the printer](../website/docs/java/printer.md) to see why the
printer itself must check every fence.

In a simulation, use `Coordination.serve(group, idleTimeout)`. The service
and its local sessions share the voters' clock. If a test wraps the service
to lose a reply, pass `group::nowMillis` to `Coordination.connect` as its
second argument.

## Check a change

After `./gradlew build`, run `./test-guide.sh` to check the programs in the
[Java guide](../website/docs/java/first-order.md) against the standalone jar.

`./gradlew check` runs JUnit 5, seeded simulation, Javadoc, Error Prone, the
Checker Framework nullness checker, SpotBugs and Spotless. It also inspects the
standalone jar and reruns the tree tests against that jar. `./gradlew spotlessApply`
formats the sources. Change dependency versions in [the catalog](gradle/libs.versions.toml).
