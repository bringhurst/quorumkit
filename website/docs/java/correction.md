---
slug: /java/first-order
sidebar_label: Java
description: Run one Raft voter in memory, then start three JVMs and check what each one applied.
---

import VoterKeys from '@site/src/components/VoterKeys.mdx'
import StopVoters from '@site/src/components/StopVoters.mdx'

# Java: Correct a Registry entry with Raft

Dave has written to the National Goose Registry about file 1042.
He inspected the goose. The goose is Steve.

Alice finds Dave's name in the wrong box. She needs to put Steve on
the sign and fill in the box marked “Previous name.” Can she do both
with one call?

<span id="open-for-business" />

## Getting started

Use JDK 25, [Elan](https://github.com/leanprover/elan), CMake 3.24 or
newer, Ninja, C and C++20 compilers, `protoc` and the protobuf development
library. On Ubuntu, install `ninja-build protobuf-compiler libprotobuf-dev`
alongside CMake and the compilers. On macOS, install the Xcode command
line tools and run `brew install cmake ninja protobuf`.

From the root of [your checkout](https://github.com/bringhurst/quorumkit),
build the JAR and native libraries. Keep this shell open in `api/java/`.

```sh
cd api/java
./gradlew build
```

<span id="put-the-question-in-the-order" />

## One voter on one machine

The [state machine][machine] starts with `Dave`. The command contains
just the five UTF-8 bytes of `Steve`. When the correction runs, the
machine has both names. Which argument to `Transition` sends the old
one back to Alice? Save this as `Correction.java`.

```java
import org.quorumkit.machine.Codec;
import org.quorumkit.machine.StateMachine;
import org.quorumkit.machine.Transition;
import org.quorumkit.raft.Raft;

void main() throws InterruptedException {
  var names =
      StateMachine.returningCustomResult(
          "Dave", Codec.utf8(), (previousName, newName) -> new Transition<>(newName, previousName));

  try (var replica = Raft.inMemory("registry").open(names)) {
    IO.println("Before: " + replica.submit("Steve"));
    IO.println("After: " + replica.readWithQuorum());
  }
}
```

Run the source file with JDK 25. `java` compiles it in memory and calls
`main`. The JAR contains the Java API. The JVM loads the Raft driver
from `build/native`.

```sh
java --enable-native-access=ALL-UNNAMED -Djava.library.path=build/native \
  -cp build/libs/quorumkit-all.jar Correction.java
```

```text
Before: Dave
After: Steve
```

`submit` waits for the correction to commit and this replica to apply it.
The first value in `Transition` becomes the state, Steve. The second goes
back to Alice, so she can write Dave in the box. `readWithQuorum()` checks
with a majority and returns Steve.

One voter makes a majority here. It elects itself before `open` returns.
Each run starts with a fresh log in memory. Try submitting *Shirley*
just before Alice's correction. What will she put in the box?

## Three voters in separate processes

Now give each voter its own sign. Only the leader submits the correction.
How long can a sign still say Dave?

Save this as `RegistryPeer.java`. You'll start a JVM for each of `a`, `b`
and `c` with its own log directory, TLS directory and the same voter list.

```java
import java.nio.file.Files;
import java.nio.file.Path;
import java.time.Duration;
import org.quorumkit.machine.Codec;
import org.quorumkit.machine.StateMachine;
import org.quorumkit.raft.Raft;
import org.quorumkit.raft.Transport;

void main(String[] args) throws Exception {
  var names = StateMachine.returningNewState("Dave", Codec.utf8(), (oldName, newName) -> newName);
  var tls = Transport.tls(Path.of(args[2]), Duration.ofMillis(500));
  var group = Raft.group("registry").localPeer(args[0]).directory(Path.of(args[1])).transport(tls);
  var running = Path.of(args[3]);
  var wait = Duration.ofSeconds(10);

  // Each directory starts empty. On restart the voter must use its saved log.
  try (var replica = group.bootstrap("a", "b", "c").open(names)) {
    // A new leader opens its term with an entry that leaves the sign alone.
    replica.awaitAppliedAfter(0, wait);

    if (replica.status().leaderReady()) {
      replica.submit("Steve");
    }

    // The correction could arrive between the two calls. Read the index
    // first so we never wait for an entry beyond a correction we missed.
    long index = replica.status().appliedIndex();
    while (replica.readLocal().equals("Dave")) {
      replica.awaitAppliedAfter(index, wait);
      index = replica.status().appliedIndex();
    }

    IO.println(args[0] + ": " + replica.readLocal());

    // A slower voter may still need this one to learn about the commit.
    while (Files.exists(running)) {
      Thread.sleep(Duration.ofMillis(50));
    }
  }
}
```

Install Boost 1.83 or newer and OpenSSL 3.5 or newer with its command line
tools. In `api/java/`, build the TLS transport and compile `RegistryPeer.java`
once. Each JVM will load `RegistryPeer.class` from `build/voters`.

```sh
./gradlew build -Ptransport=true
javac -cp build/libs/quorumkit-all.jar -d build/voters RegistryPeer.java
```

<VoterKeys />

```sh
java --enable-native-access=ALL-UNNAMED -Djava.library.path=build/native \
  -cp build/voters:build/libs/quorumkit-all.jar RegistryPeer \
  a "$registry/log-a" "$registry/a" "$registry/running" & a=$!

java --enable-native-access=ALL-UNNAMED -Djava.library.path=build/native \
  -cp build/voters:build/libs/quorumkit-all.jar RegistryPeer \
  b "$registry/log-b" "$registry/b" "$registry/running" & b=$!

java --enable-native-access=ALL-UNNAMED -Djava.library.path=build/native \
  -cp build/voters:build/libs/quorumkit-all.jar RegistryPeer \
  c "$registry/log-c" "$registry/c" "$registry/running" & c=$!
```

```text
a: Steve
b: Steve
c: Steve
```

The first wait gives the group time to elect a leader and apply its
opening entry. When the leader submits Steve, two voters can commit
the change. The third sign can still say Dave until a later heartbeat
brings news of the commit.

Each JVM checks its own sign with `readLocal()`. Even after it prints
Steve, the replica keeps serving while the main thread waits.

<StopVoters />

For separate hosts, [enroll each voter](../how-to/build-and-test.md#connect-two-peers-over-tls)
under its Raft name. Keep its private key on that host. A listener
failure can leave a new log on disk. Check the cause and reopen the log.

## How many copies of the correction will we print? {#how-many-times-do-we-print-the-receipt}

Put `printer.print(previousName)` inside the transition and all three
voters can print it. Recovery can print another copy. Give each voter
the same rule and keep I/O at the desk. Put dates and request IDs in
the command so every voter sees the same ones.

Use `bootstrap` once per new directory. [Reopen an existing voter](./restart.md)
with its saved log. If the leader loses power just after replying to
Alice, can the voter that still lists Dave as a goose [win the
election](../raft/index.md)? [Try the crash in Java](./lost-leader.md).

## Use the library in your own application

Put `build/libs/quorumkit-all.jar` on the class path. It packages Jackson
under `org.quorumkit.internal`. Keep the native access flag and point
`java.library.path` at the matching libraries. Open
`build/docs/javadoc/index.html` for the API. To move the application,
[pack the JAR and native SDK together](../how-to/package.md#will-the-java-bridge-find-the-driver).

- Run [the same state machine on Paxos](./two-tills.md) or [read and write one value with ABD](./doors.md).
- [Check a BPCon certificate](./verify.md) with the optional OpenSSL build.
- [Check on a silent printer](./probe.md) with SWIM.
- [Coordinate workers](./printer.md) with sessions and fencing tokens.
- [Time a request](./telemetry.md) and count the packets it took.

[machine]: https://github.com/bringhurst/quorumkit/blob/master/api/java/src/main/java/org/quorumkit/machine/StateMachine.java
