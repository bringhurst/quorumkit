---
sidebar_label: 'Java: Watches and versions'
---

# We've had two Steves

Alice has spent three days drawing Steve for the cover of the annual
report. She checks the name on the board before sending the portrait
to press. It still says Steve.

Bob asks which way the goose is facing.

The first Steve has a white patch over his left eye. The second Steve
has a white patch over his right eye.

Should the press accept the portrait?

## Watch the sign

Alice drew the goose in file 1042 at the National Goose Registry.
While she was drawing, Bob changed the name on the board to Shirley.
Then he changed it to Steve for the goose in file 1046.

The Registry keeps the name at `/name` in a tree of small values. Each
path has a version. Alice can watch the name and ask the tree to create
`/cover` only if the version she saw when she started drawing still holds.

[Build the Java library](./correction.md#getting-started) and save
this as `Cover.java` in `api/java/`. Predict three answers. What name
will Alice see? Will the transaction pass? Will `/cover` be empty?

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

    try (var bob = Coordination.connect(service);
        var alice = Coordination.connect(service)) {
      var board = bob.node("/name", Codec.utf8());
      board.create("Steve");

      var coverTitle = alice.node("/name", Codec.utf8());
      var approvedCover = alice.node("/cover", Codec.utf8());

      try (var titleChanges = coverTitle.watch()) {
        var nameAtSketch = titleChanges.next(watchTimeout).current().orElseThrow();

        // Both changes land between Alice's two looks at the board.
        board.compareAndSet(nameAtSketch.version(), "Shirley");
        board.compareAndSet(board.read().version(), "Steve");

        var nameAtProof = titleChanges.next(watchTimeout).current().orElseThrow();
        IO.println(nameAtProof.value());

        // Checking the version and accepting the cover must share one log entry.
        boolean approved =
            alice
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

Where did Shirley go? A watch shows the value and child paths together
at a tree revision. After the first `next`, each call waits for a newer
revision. Even an edit to another path can wake the caller. By the time
Alice asks again, both edits have gone through and the board says Steve.

## Approve the drawing

The two Steves have different versions. That's enough for the tree to
refuse the first portrait and leave `/cover` empty. Deleting and
recreating `/name` would change its version too.

Why check the version **inside** the transaction? Give Bob one more
edit between `next` and `commit`. A check on Alice's laptop would miss
it. The replicas check the version and create the cover in one log entry.

Try the portrait with the patch over the right eye. In `checkVersion`,
use `nameAtProof.version()` and change the filename to `"portrait-2"`.
Run it again. The last two lines trade places.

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

The Registry now has one approved cover and two people with their
fingers on the [Print button](./printer.md).
