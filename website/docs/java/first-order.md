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
each of `a`, `b` and `c`. Give each the same voter list and a directory
of its own. Save this as `MoonPeer.java`.

```java
import java.io.FileDescriptor;
import java.io.FileOutputStream;
import java.nio.file.Path;
import java.time.Duration;
import org.quorumkit.machine.Codec;
import org.quorumkit.machine.StateMachine;
import org.quorumkit.raft.Raft;
import org.quorumkit.shop.PipeTransport;

void main(String[] args) throws Exception {
  var names = StateMachine.returningNewState("Moon", Codec.utf8(), (oldName, newName) -> newName);
  var group = Raft.group("moon").localPeer(args[0]).directory(Path.of(args[1]));
  var wait = Duration.ofSeconds(10);

  try (var out = new FileOutputStream(FileDescriptor.out);
      var pipes = new PipeTransport(args[0], System.in, out);
      var replica = group.transport(pipes).bootstrap("a", "b", "c").open(names)) {
    replica.awaitAppliedAfter(0, wait);

    if (replica.status().leaderReady()) {
      replica.submit("Steve");
    }

    long index = replica.status().appliedIndex();
    while (replica.readLocal().equals("Moon")) {
      replica.awaitAppliedAfter(index, wait);
      index = replica.status().appliedIndex();
    }

    pipes.report(replica.readLocal());
  }
}
```

Run this from `api/java/` with Python 3.11 or newer. Gradle built the
shop's [pipe transport][pipes] in `build/classes/java/test`. The
[launcher](../raft/processes.md) passes the voter name and directory as
`args[0]` and `args[1]`. It connects the JVMs with private pipes on this
machine and removes the directories on exit.

```sh
python3 ../python/examples/cluster.py java --enable-native-access=ALL-UNNAMED \
  -Djava.library.path=build/native \
  -cp build/libs/quorumkit-all.jar:build/classes/java/test MoonPeer.java
```

```text
a: Steve
b: Steve
c: Steve
```

The first wait gives the group time to elect a leader and apply its
opening entry. The leader submits *Steve*. Two voters can commit the
sale. The third may hear about it on the next heartbeat. Each cashier
checks its own sign with `readLocal()`. The launcher waits for all
three reports, prints them in voter order and stops the group.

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
- [Coordinate workers](./printer.md) with sessions and fencing tokens.
- [Time an order](./telemetry.md) and count the packets it took.

[machine]: https://github.com/bringhurst/quorumkit/blob/master/api/java/src/main/java/org/quorumkit/machine/StateMachine.java
[pipes]: https://github.com/bringhurst/quorumkit/blob/master/api/java/examples/org/quorumkit/shop/PipeTransport.java
