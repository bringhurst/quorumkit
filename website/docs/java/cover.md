---
sidebar_label: 'Java: Watches and versions'
---

# We've had two Steves

Ada is drawing the cover of the lunar almanac. It says *Steve*, with a
little portrait of the customer who bought the name.

While she's drawing, Bo buys *Shirley*. Then somebody else buys *Steve*.
Ada checks the spelling one last time. Perfect!

Whose portrait is on the cover?

## Watch the sign

The art department needs two things: a way to notice a sale and a way
to say “approve this cover if the sale I saw is still the latest one.”
QuorumKit has a state machine for jobs like this. It's a tree of small
values, each with a path and a version.

We'll put the name at `/name` and the approved artwork at `/cover`.
[Build the Java library](./first-order.md#open-for-business) and save
this as `Cover.java` in `api/java/`.

```java
import java.time.Duration;
import org.quorumkit.coordination.Coordination;
import org.quorumkit.coordination.Tree;
import org.quorumkit.machine.Codec;
import org.quorumkit.raft.Simulation;

void main() throws InterruptedException {
  var artDepartment = Simulation.group("art").voters("a", "b", "c").seed(42);
  var sessionIdleTimeout = Duration.ofSeconds(30);
  var watchTimeout = Duration.ofSeconds(2);

  try (var cluster = artDepartment.open(Tree.stateMachine())) {
    var service = Coordination.serve(cluster, sessionIdleTimeout);

    try (var shopSession = Coordination.connect(service);
        var artistSession = Coordination.connect(service)) {
      // The cashier and the artist see the same sign through separate sessions.
      var shopSign = shopSession.node("/name", Codec.utf8());
      shopSign.create("Steve");

      var coverTitle = artistSession.node("/name", Codec.utf8());
      var approvedCover = artistSession.node("/cover", Codec.utf8());

      try (var titleChanges = coverTitle.watch()) {
        var nameAtSketch = titleChanges.next(watchTimeout).current().orElseThrow();

        // Two customers arrive while Ada draws the first portrait.
        shopSign.compareAndSet(nameAtSketch.version(), "Shirley");
        shopSign.compareAndSet(shopSign.read().version(), "Steve");

        var nameAtProof = titleChanges.next(watchTimeout).current().orElseThrow();
        IO.println(nameAtProof.value());

        // Approve the portrait only if it belongs to the original sale.
        boolean approved =
            artistSession
                .transaction()
                .checkVersion(coverTitle, nameAtSketch.version())
                .create(approvedCover, "portrait-1")
                .commit();
        IO.println(approved);
        IO.println(approvedCover.readIfPresent().isEmpty());
      }
    }
  }
}
```

```sh
java --enable-native-access=ALL-UNNAMED -Djava.library.path=build/native \
  -cp build/libs/quorumkit-all.jar Cover.java
```

```text
Steve
false
true
```

Where did Shirley go? The first `next` showed Ada the sign. By the time
she looked again, both sales had gone through. A watch shows the value
and child paths together at a tree revision. Each later `next` waits for
a newer revision. Even an edit to another path can wake you up.

## Approve the drawing

What if one more order comes in between `next` and `commit`? That's why
the version check lives **inside** the transaction. The replicas check
the version and create the cover in one log entry. The two Steves have
different versions, so the check fails and `/cover` never gets created.
Deleting and recreating `/name` would change its version too.

Draw the new customer. In `checkVersion`, replace `nameAtSketch.version()`
with `nameAtProof.version()`. Change the filename to `"portrait-2"` and
run it again. Now the last two lines trade places.

## What if the reply goes missing?

`false` is an answer. Silence takes a little more work. Each connection
opens a session. A session sends one mutation at a time, and the tree
keeps its last reply. If the session becomes `SUSPENDED`, call `resume()`
on that session. It sends the same request number. You get the path of
the last successful edit, or an empty result for a failed comparison.
An expired session has lost that slot.

[CoordinationTest](https://github.com/bringhurst/quorumkit/blob/master/api/java/src/test/java/org/quorumkit/coordination/CoordinationTest.java)
loses a reply, takes a snapshot, kills the leader and recovers the path
on its successor.

We have one approved cover. We also have two people with their fingers
on the [Print button](./printer.md).
