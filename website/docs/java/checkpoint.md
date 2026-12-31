---
sidebar_label: 'Java: Save the till'
---

# Can we throw away the vote for Alice's copy?

Alice asks two desks to charge the Registry's $100 fund a dollar for a certified
copy for Steve. They save the fee book through slot 1 and erase the
votes that got them there. Bob files for Shirley in slot 2.

Now the third desk opens for the afternoon. Which requests must it
replay? Alice would like [her original receipt](./retry.md). Which
balance will it show?

Save this as `SavedTill.java` in `api/java/`. The examples JAR contains
[Till][till]. Use the [Java build tools](./correction.md#getting-started).

```sh
./gradlew build
java --enable-native-access=ALL-UNNAMED -Djava.library.path=build/native \
    -cp build/libs/quorumkit-all.jar:build/libs/quorumkit-examples.jar SavedTill.java
```

```java
import java.io.IOException;
import org.quorumkit.paxos.Paxos;
import org.quorumkit.paxos.Simulation;
import org.quorumkit.registry.Till;
import org.quorumkit.registry.Till.Receipt;
import org.quorumkit.registry.Till.Request;

void main() throws IOException {
  var fund = Paxos.majority("fees", 3).withCheckpoints("till/1");
  var alice = new Request("Alice", 7, "Steve");
  var bob = new Request("Bob", 7, "Shirley");

  try (var book = new Simulation<>(fund, 42, Till.machine())) {
    // The third desk misses the original requests and both checkpoints.
    book.crash(2);
    book.prepare(0);
    book.drain();
    book.submit(0, alice);
    book.drain();

    book.saveCheckpoint(0);
    book.saveCheckpoint(1);

    book.submit(0, bob);
    book.drain();

    // Peer 2 restores the first receipt. Only the second request needs replay.
    book.restart(2);
    book.prepare(2);
    book.drain();
    IO.println("Restored through slot " + book.status(2).cut());
    for (var charge : book.applied(2)) {
      IO.println("Replayed " + charge.command().applicant());
    }

    long retry = book.submit(2, alice);
    book.drain();
    var charge = book.applied(2).getLast();
    if (charge.slot() == retry
        && charge.command().equals(alice)
        && charge.result() instanceof Receipt copy) {
      IO.println("Alice's receipt: $" + copy.balance());
    }
    IO.println("In the fund: $" + book.readLocal(2).balance());

    // B still has the old checkpoint. Ask C how much it can skip on restart.
    book.saveCheckpoint(2);
    book.crash(1);
    book.restart(1);
    book.catchUp(1, 2);
    book.drain();
    IO.println("Back at B: $" + book.readLocal(1).balance());
  }
}
```

```text
Restored through slot 1
Replayed Bob
Alice's receipt: $99
In the fund: $98
Back at B: $98
```

<span id="why-does-adas-receipt-still-say-99" />

## Why does Alice's receipt still say $99?

The **cut** is the last slot included in the saved fee book. Each of the first two
cashiers offers a checkpoint through slot 1. That copy includes
Alice's number, request and original receipt. Replaying Bob's charge spends the
second dollar. The retry uses slot 3 and returns Alice's original receipt.

Try moving both calls to `saveCheckpoint` after Bob's charge. Predict the
cut and the replay lines. Now leave one cashier's copy at slot 1. The
new cashier counts its own promise and the first one that arrives.
Which copy wins?

## Can B open again without another election?

After B restarts, its saved till still shows $99. C has closed slot 3.
`book.catchUp(1, 2)` asks C for the next gap in B's log. C offers its
till. B saves that copy with its own promise and later votes. It can now
show the $98 balance. C keeps taking fees.

Try removing `book.saveCheckpoint(2)`. C can send B the decisions for
slots 2 and 3. Check `book.applied(1)` to see the difference. A leader
can send up to 256 decisions at once. Ask again when there is more to
learn. A missing reply tells B nothing about the latest balance. Use a
[read barrier](./balance.md) when the applicant needs a fresh answer.

## What goes on disk?

Choose `withCheckpoints` when starting a fresh group. Give every peer
the same format name and state codec. `Till.machine()` calls
`snapshotsWith` to save all the receipts with the balance. The state
can take up to 8 MiB. Choose the format when creating the group. A full
log leaves the format name empty.

With a [step driver][replica], call `saveCheckpoint()` after applying
the requests. It closes the slots through `status().delivered()` and
returns the new cut. Finish any pending reads first. The driver drops
read tickets through the cut. A new read needs a new marker.

A issues a charge and a read marker. Neither has a second vote yet.
`delivered()` still says zero. `issued()` says two. A can fit 65,534
more slots before the first checkpoint. Use `status().headroom()` in
Java or `GetStatus().Headroom()` in C++ to count them. Each reports an
empty result on a follower. A follower knows the end of its own window
and the size of its last checkpoint. Only the leader assigns new slots.

The window ends at `lastOpen()`, including that slot. Each checkpoint
can move the end up to slot `Long.MAX_VALUE`. Saving that last slot
leaves zero headroom. A checkpoint also preserves the promise on disk.
It cannot free up another ballot.

`Journal.directory(path)` gives Java and C++ the same [files and writer lock](../paxos/power.md#which-file-should-b-trust).
A checkpoint starts a new base with the current promise and every vote
above the cut. The next vote appends one batch. After a crash, call
`fund.reopen` with the same directory and machine. `readLocal()`
now starts at the checkpoint. Prepare a fresh ballot to recover the
suffix. A missing page can stall takeover. `retry()` asks for it again.
Call `prepare()` for a new quorum if the source goes away.

What if the network loses the first copy of every page? A new ballot
changes the page identity. Starting a new ballot on every timeout can
leave B asking for the first page all afternoon. The [managed cashier](./cashiers.md)
repeats a missing page request on the same ballot. If that retry also
times out, a new ballot can find another copy. [Try losing the page][timer]
once and then losing every copy in the first ballot.

## Can a full till still save a checkpoint?

Yes. On a [managed cashier](./cashiers.md), call
`client.saveCheckpoint(Duration.ofSeconds(5))`. The owner finishes any
read that still needs its marker or waits for that caller to leave. It
then saves through the last consecutive decision. The save uses no
slot. Calling it again with nothing new to save returns the same `cut()`
with `advanced()` false. A full-log group refuses the call.

Call `client.progress()` to see the last completed event, the checkpoint
size in bytes and how many callers are waiting. Callers that overlap
one save share the result. A timeout can leave a save in progress.
A failed disk operation stops the owner. Keep the directory and reopen
it to find the last publication that survived.

### How much room should A keep?

By default each open starts with manual saves. To ask a managed peer to
save as its window fills, call `client.checkpointWhenRemaining(1024)`.
That leaves 1,024 slots for work in flight. Choose the reserve from the
peak rate of commands and read markers, the worst time to save and retry,
and the work that can arrive before the next check. At 200 slots per
second, four seconds cost 800 slots. Another 100 queued requests bring
the estimate to 900 slots.

The leader counts every issued slot. A follower uses the end of its
own delivered prefix. Enable the policy on each voter that needs it.
A hole can prevent a cut. A codec can refuse to encode the book. In
either case the leader protects the reserve by refusing new calls. Let
the missing decisions arrive. After an encoding error, check the failure
in `progress()` and retry the save manually. A stalled disk can still
stop progress on that peer.

### What does Bob get on a retry?

Try a [one-voter C++ driver](https://github.com/bringhurst/quorumkit/blob/master/api/cpp/examples/paxos/fees.cpp)
with the [installed SDK](../how-to/package.md). From the repository root:

```sh
cmake -S api/cpp/examples/paxos -B build/fees -DCMAKE_PREFIX_PATH="$HOME/.local/quorumkit"
cmake --build build/fees --target fees
./build/fees/fees
```

Bob pays 7 under request 41 and loses the reply. The driver saves a
checkpoint. Bob pays 2 under request 42. A second driver opens the
same memory journal and prepares a new ballot. Can Bob still recover
his first answer? A worker still has a pin on the first book. Which
total can it recover after the new leader saves 9?

```text
Cut 1, slots left 65535 -> 65536
Request 41: 7, total 9
Pinned slot 1, total 7
```

The first charge lives in the checkpoint. The next vote brings back
the second charge. The book stores one byte each for the request number,
amount and original total. It rejects another amount under request 41.

`PinCheckpoint(1)` asks for a published checkpoint covering at least
slot 1. The pin keeps that book alive across a new save and a restart.
`Encode("district-2026", 1)` records this group's instance and the first
slot covered by the retry table. `CheckpointCopy::Read` checks the
instance, voting policy, format and checksum. `Book::Restore` checks
every receipt. Keep the original journal to restart the voter. The
[offline book](../paxos/checkpoint.md#which-book-did-the-worker-copy)
has no promise or votes. All data disappears when this process exits.

### Can Java check the same book?

Between calls on the replica owner, use `replica.pinCheckpoint(1)` to
select a published copy through at least slot 1. An empty optional
means the requested cut is still ahead. A full-log group refuses the
call. Pass the pin to a worker. Close it with try-with-resources after
`copy.encode("district-2026", 1)` returns.

On a platform thread, call `CheckpointCopy.read(group, "district-2026", bytes, machine)`.
Check `cut()`, `resultsFrom()` and `state()` on the returned book. The
application checks its saved results. The reader needs the original
voting policy and codec. It opens no voter or journal.

## Can C use a late page if the checksum matches?

B promises C a copy through slot 1. A read marker in slot 2 leaves
the balance alone. B saves the same balance through slot 2 and restarts.
C asks for a fresh copy. Just then the last page of the first copy
arrives. Should C start taking fees?

[Follow B from Java to C++ and back][exchange]. The two copies have
identical bytes. The late page names the old ballot, generation and cut.
C waits for the page that matches its new promise.

[exchange]: https://github.com/bringhurst/quorumkit/blob/master/api/java/src/test/java/org/quorumkit/paxos/ExchangeTest.java
[timer]: https://github.com/bringhurst/quorumkit/blob/master/api/java/src/test/java/org/quorumkit/paxos/PageTimerTest.java
[till]: https://github.com/bringhurst/quorumkit/blob/master/api/java/examples/org/quorumkit/registry/Till.java
[replica]: https://github.com/bringhurst/quorumkit/blob/master/api/java/src/main/java/org/quorumkit/paxos/Replica.java
