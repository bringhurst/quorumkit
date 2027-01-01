---
sidebar_label: 'Java: Wake a quiet book'
description: Ask a Raft voter to capture a fee after ten quiet milliseconds. Expire its space reading at the same tick and try again.
---

# Which alarm wakes the fee book?

A keeps the National Goose Registry's fee book. Bob pays 7 just before
closing. Alice wants a snapshot when the oldest change has waited ten
milliseconds. A can save it even if nobody pays another fee. What if
Alice's last space reading expires at the same instant?

## Run one voter on a virtual clock

Start in `api/java/` with JDK 25 and the [native build tools](../how-to/build-and-test.md).
Build the standalone jar and native bridge:

```sh
./gradlew build
```

Save this as `Alarm.java` in the same directory. The simulation uses
one voter, one memory store and no sockets. `advanceTime` moves the
clock in milliseconds and runs the events that fall due.

```java
import java.time.Duration;
import java.util.Optional;
import java.util.OptionalLong;
import org.quorumkit.machine.Codec;
import org.quorumkit.machine.StateMachine;
import org.quorumkit.raft.Simulation;
import org.quorumkit.raft.SnapshotPolicy;
import org.quorumkit.raft.SnapshotPool;

void main() throws InterruptedException {
  var book =
      StateMachine.returningNewState(0L, Codec.int64(), Long::sum)
          .snapshotsWith("sum/1", Codec.int64());
  var age = Duration.ofMillis(10);
  var policy =
      new SnapshotPolicy(OptionalLong.empty(), OptionalLong.empty(), Optional.of(age), 100);
  int mib = 1 << 20;
  var request =
      new SnapshotPool.Request(
          policy,
          SnapshotPolicy.Check.ROUTINE,
          8,
          256,
          4096,
          4096,
          0,
          OptionalLong.of(mib),
          Optional.empty());

  try (var pool = new SnapshotPool(1, mib, mib, 4096, Optional.empty());
      var group = Simulation.group("fees").voters("a").open(book)) {
    var a = group.awaitLeader();
    a.submit(7L);
    a.scheduleSnapshots(pool, request, age);
    group.advanceTime(age);
    IO.println(a.snapshotSchedule().state() + " at " + a.status().snapshotIndex());

    a.scheduleSnapshots(pool, request, Duration.ofSeconds(1));
    group.advanceTime(Duration.ofMillis(1));
    var saved = (SnapshotPool.Saved) a.snapshotSchedule().last().orElseThrow();
    IO.println(saved.trigger() + " at " + saved.cut().index());

    group.crash(a);
    var back = group.restart("a");
    IO.println(back.snapshotSchedule().state() + " total " + back.readLocal());
  }
}
```

```sh
java --enable-native-access=ALL-UNNAMED -Djava.library.path=build/native \
  -cp build/libs/quorumkit-all.jar Alarm.java
```

Expect:

```text
NEED_SPACE at 0
AGE at 2
OFF total 7
```

A's election writes a no-op at index 1. The fee at 2 starts the age
clock. The first reading lasts ten milliseconds. Expiration wins the
tie, so the writer leaves the log in place. The new reading lasts one
second. It covers the next check. The fee has already waited long
enough and the age limit can bypass the 100-entry gap.

A restores 7 on the next open. Each open starts with automatic capture
off. The simulation keeps the memory store through a voter crash.
Closing the group releases that store. Delete `Alarm.java` when done.
For a process restart, [use a voter directory](./restart.md).

## Set the allowance

The example gives the pool one job, 1 MiB of memory and 1 MiB of
staging space. Leave 4,096 bytes for required writes. The request allows
eight bytes for the total, 256 bytes for application buffers and 4,096
bytes of growth. Round the stage to 4,096-byte blocks. Zero asks for the
current applied index. The volume has 1 MiB free. The last field leaves
follower replay protection off.
These are [synthetic readings](../raft/freeze.md#keep-the-slot-with-the-bytes).

For a live voter, measure space outside the owner. Pass the remaining
life of the allowance when calling `scheduleSnapshots`. Refresh it when
capacity changes. Give the pool one clock and keep it open through the
last voter. Calling `stopSnapshots` cancels the local alarm and returns
to manual saves. A manual save and a new applied entry can each change
the next check.

`snapshotSchedule()` copies the last check and the next alarm without
entering the owner loop. `IDLE` waits for another applied entry.
`ARMED` keeps one queued check even if more fees arrive at the same
tick. A busy pool schedules another check after 250 ms. A rate or
backoff alarm uses the delay from the native writer. `NEED_SPACE`
requires a fresh allowance. After `PAUSED`, check the codec and limits
before registering another schedule.

The codec runs on the voter thread. Include that pause in the budget
for the application and the election timers. After a codec failure,
inspect the configuration and the [last save](../raft/last-update.md#did-the-save-finish)
before scheduling again. A failed required log edit or an uncertain
publication stops the voter. Preserve the store for inspection.
