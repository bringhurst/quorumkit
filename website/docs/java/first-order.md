---
sidebar_label: Java
description: Run one Raft voter in memory, then start three JVMs and check what each one applied.
---

# Java: What was the Moon called before Steve?

Ada buys a new name for the Moon. She wants the old one on her receipt.
You read *Moon*. Bo buys *Shirley*. You sell Ada *Steve*. What should
her receipt say?

<span id="getting-started" />

## Getting started {#open-for-business}

Use JDK 25, [Elan](https://github.com/leanprover/elan), CMake 3.24 or
newer, Ninja, C and C++20 compilers, `protoc` and the protobuf development
library. On Ubuntu, install `ninja-build protobuf-compiler libprotobuf-dev`
alongside CMake and the compilers. On macOS, install the Xcode command
line tools and run `brew install cmake ninja protobuf`.

From the root of [your checkout](https://github.com/bringhurst/quorumkit),
build the JAR and native libraries. Keep this shell open in `api/java/`.
The `moon` function runs a Java source file with the library on its class path.

```sh
cd api/java
./gradlew build

moon() {
  java --enable-native-access=ALL-UNNAMED -Djava.library.path=build/native \
    -cp build/libs/quorumkit-all.jar "$@"
}
```

<span id="put-the-question-in-the-order" />

## One voter on one machine

Put the question in the order. The [state machine][machine] has the
old name in hand when it applies the new one. Return the old name to
that customer. Save this as `Moon.java`.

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
    IO.println(replica.submit("Shirley"));
    IO.println(replica.submit("Steve"));

    IO.println(replica.readWithQuorum());
  }
}
```

```sh
moon Moon.java
```

```text
Moon
Shirley
Steve
```

Bo gets *Moon*. Ada gets *Shirley*. The astronomers get *Steve*.
`submit` waits for the command to commit and this replica to apply it.
The first value in `Transition` becomes the state. The second goes back
to the caller. `readWithQuorum()` checks with a majority before answering.

One voter makes a majority here. It elects itself before `open` returns.
Run it again. Each run starts with a fresh log in memory.

## Three voters in separate processes

Can all three cashiers see Steve after a single sale? Start one JVM for
each of `a`, `b` and `c`. Each voter gets a log directory, a TLS
directory and the same voter list. Save this as `MoonPeer.java`.

```java
import java.nio.file.Files;
import java.nio.file.Path;
import java.time.Duration;
import org.quorumkit.machine.Codec;
import org.quorumkit.machine.StateMachine;
import org.quorumkit.raft.Raft;
import org.quorumkit.raft.Transport;

void main(String[] args) throws Exception {
  var names = StateMachine.returningNewState("Moon", Codec.utf8(), (oldName, newName) -> newName);
  var tls = Transport.tls(Path.of(args[2]), Duration.ofMillis(500));
  var group = Raft.group("moon").localPeer(args[0]).directory(Path.of(args[1])).transport(tls);
  var running = Path.of(args[3]);
  var wait = Duration.ofSeconds(10);

  try (var replica = group.bootstrap("a", "b", "c").open(names)) {
    replica.awaitAppliedAfter(0, wait);

    if (replica.status().leaderReady()) {
      replica.submit("Steve");
    }

    long index = replica.status().appliedIndex();
    while (replica.readLocal().equals("Moon")) {
      replica.awaitAppliedAfter(index, wait);
      index = replica.status().appliedIndex();
    }

    IO.println(replica.readLocal());
    while (Files.exists(running)) {
      Thread.sleep(Duration.ofMillis(50));
    }
  }
}
```

Install Boost 1.83 or newer, OpenSSL 3.5 or newer with its command line
tools and Python 3.11 or newer. Run this from `api/java/`:

```sh
./gradlew build -Ptransport=true
python3 ../python/examples/voters.py java --enable-native-access=ALL-UNNAMED \
  -Djava.library.path=build/native -cp build/libs/quorumkit-all.jar MoonPeer.java
```

```text
a: Steve
b: Steve
c: Steve
```

The [launcher](../raft/processes.md) passes the voter name, log directory,
TLS directory and run file in that order. It creates temporary keys for
this run. The JVMs talk directly to one another over TLS. They share
one machine and lose power together.

The first wait gives the group time to elect a leader and apply its
opening entry. The leader submits *Steve*. Two voters can commit the
sale. The third may hear about it on the next heartbeat. Each cashier
checks its own sign with `readLocal()`. The replica keeps serving while
the main thread waits. After all three reports, the launcher removes
the run file. Each replica closes its listener on the way out.

For separate hosts, [enroll each voter](../how-to/build-and-test.md#connect-two-peers-over-tls)
under its Raft name. Keep its private key on that host. A listener
failure can leave a new log on disk. Check the cause and reopen the log.

## How many times do we print the receipt?

Put `printer.print(previousName)` inside the transition and all three
voters can print it. Recovery can print another copy. Give each voter
the same rule and keep I/O at the counter. Put dates and order IDs in
the command so every voter sees the same ones.

Use `bootstrap` once per new directory. [Reopen an existing voter](./restart.md)
with its saved log. To see which orders survive an election,
[crash the leader in a simulation](./lost-leader.md).

## Use the library in your own application

Put `build/libs/quorumkit-all.jar` on the class path. It packages Jackson
under `org.quorumkit.internal`. Keep the native access flag and point
`java.library.path` at the matching libraries. Open
`build/docs/javadoc/index.html` for the API. To move the application,
[pack the JAR and native SDK together](../how-to/package.md#will-the-java-bridge-find-the-driver).

- Run [the same state machine on Paxos](./two-tills.md) or [read and write one value with ABD](./doors.md).
- [Check a signed BPCon receipt](./verify.md) with the optional OpenSSL build.
- [Check on a silent printer](./probe.md) with SWIM.
- [Coordinate workers](./printer.md) with sessions and fencing tokens.
- [Time an order](./telemetry.md) and count the packets it took.

[machine]: https://github.com/bringhurst/quorumkit/blob/master/api/java/src/main/java/org/quorumkit/machine/StateMachine.java
