---
sidebar_label: Java
description: Run a Java Raft replica, submit two commands and put the previous value on each receipt.
---

# Java: What was the Moon called before Steve?

Ada has a small request. When she buys a new name for the Moon, she'd
like the old one on the receipt. Something to tell the grandchildren.

Easy. Read the name, change it to Steve, print the name you read.

Now put Bo in the shop. You read *Moon*. Bo buys *Shirley*. You sell
Ada *Steve*. What's wrong with her receipt?

## Put the question in the order

The person changing the sign has the old name right there. Let's have
them hand it back. Use the [Java state machine][machine] to change the
name and return the old one in the same step.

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
    // Each sale puts the previous name on that customer's receipt.
    IO.println(replica.submit("Shirley")); // Bo buys the first name.
    IO.println(replica.submit("Steve")); // Ada buys the next one.

    // The astronomers want the name on the sign now.
    IO.println(replica.readWithQuorum());
  }
}
```

There are two strings in that `Transition`. The first goes back on the
shop sign. The second goes home with the customer. Try writing down the
three lines of output before you run it.

## Open for business

Use JDK 25, [Elan](https://github.com/leanprover/elan), CMake 3.24 or
newer, Ninja, C and C++20 compilers, `protoc` and the protobuf development
library. On Ubuntu, install `ninja-build protobuf-compiler libprotobuf-dev`
alongside CMake and the compilers. On macOS, install the Xcode command
line tools and run `brew install cmake ninja protobuf`.

Save the example as `api/java/Moon.java` in [your checkout](https://github.com/bringhurst/quorumkit).
From the repository root:

```sh
cd api/java
./gradlew build

moon() {
  java --enable-native-access=ALL-UNNAMED -Djava.library.path=build/native \
    -cp build/libs/quorumkit-all.jar "$@"
}

moon Moon.java
```

```text
Moon
Shirley
Steve
```

Bo gets *Moon*. Ada gets *Shirley*. The astronomers get *Steve*.

`submit` waits until the order commits and this replica applies it.
Even if a third customer gets in before Ada collects her receipt, she
gets the result of **her** order. `readWithQuorum()` checks with a
majority before answering the astronomers.

## How many times do we print the receipt?

So far there's one voter. It elects itself before `open` returns. Add
two more voters and all three will run the same transition. A voter
recovering from a crash may run it again.

Now imagine putting `printer.print(previousName)` inside that lambda.

Print the result back at the counter. Give each voter the same starting
state and the same rule for changing it. Use immutable values. If an
order needs a date or an ID, put it in the command so every voter sees
the same one.

`Codec.utf8()` turns our command into bytes and back. The shared
libraries in `build/native` let Java pass those bytes to the
[same driver](../raft/architecture-overview.md) as the C++ shop.

Run it again. Bo gets *Moon* again! Our one voter kept everything in
memory. Keep that shell open. We'll use `moon` to
[run three voters and pull the plug on one](./lost-leader.md).

## Use the library in your own application

Put `build/libs/quorumkit-all.jar` on the class path. It packages Jackson
under `org.quorumkit.internal`. Keep the native access flag and point
`java.library.path` at the matching libraries. Open
`build/docs/javadoc/index.html` for the API. To move the application,
[pack the JAR and native SDK together](../how-to/package.md#will-the-java-bridge-find-the-driver).

- Give a [Raft replica](./restart.md) a directory and recover its log after a restart.
- Run [the same state machine on Paxos](./two-tills.md) or [read and write one value with ABD](./doors.md).
- [Check a signed BPCon receipt](./verify.md) with the optional OpenSSL build.
- [Coordinate workers](./printer.md) with sessions and fencing tokens.
- [Time an order](./telemetry.md) and count the packets it took.

[machine]: https://github.com/bringhurst/quorumkit/blob/master/api/java/src/main/java/org/quorumkit/machine/StateMachine.java
