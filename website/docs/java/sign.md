---
sidebar_label: 'Java: Read the sign twice'
description: Lose every packet from a writer and watch two Java readers recover the name.
---

# Who painted the second sign?

Three signs at the Registry say *Gale* is next for inspection. Alice
puts up *Steve* at the front desk. Neither of the other doors gets the
news.

Bob has time to check the front desk before it closes. Carol arrives
later at the side entrance. Will they call in the same goose?

[Build the Java library](./first-order.md#open-for-business) and save
this as `Sign.java` in `api/java/`.

```java
import java.io.IOException;
import org.quorumkit.abd.Abd;
import org.quorumkit.machine.Codec;

void main() throws IOException {
  var group = Abd.singleWriter("inspection", 3, 0);

  try (var boards = group.simulate("Gale", Codec.utf8())) {
    // Cut both links from the front desk. Alice needs two copies for a receipt.
    boards.isolate(0);
    var alice = boards.beginWrite(0, "Steve");
    boards.drain();
    IO.println("Receipt: " + boards.receipt(alice).isPresent());
    boards.crash(0);

    // Let Bob check the front desk while the side entrance is still shut.
    boards.restart(0);
    boards.healNetwork();
    boards.isolate(2);
    IO.println("Bob: " + boards.read(1));
    boards.drain();

    // The front desk closes. Carol can now reach only her own sign and Bob's.
    boards.crash(0);
    boards.healNetwork();
    IO.println("Carol: " + boards.read(2));
  }
}
```

```sh
java --enable-native-access=ALL-UNNAMED -Djava.library.path=build/native \
  -cp build/libs/quorumkit-all.jar Sign.java
```

```text
Receipt: false
Bob: Steve
Carol: Steve
```

The sign at the side entrance still said *Gale* when Bob went home.
Try printing
`boards.status(2).local()` before the second crash. Its counter is zero.
Bob left *Steve* on his own board during [his second trip](../abd/index.md).
That's where Carol finds it. The [C++ sign][example] runs the same day.

## How long do we wait?

`boards.write(0, "Steve")` runs the deliveries for us and returns a
`WriteReceipt` when a majority answers. Try it on the isolated writer.
The queue empties first. The simulation throws `PendingException`.
Call `request()` on the exception, heal the network, call `boards.retry(0)`
and `boards.drain()`, then check `boards.receipt(request)`.

Each run has its own clock. `deliverNext()` moves it to the next packet.
`trace()` shows which packets got through. For a version with the answer,
ask for `boards.readWithTag(2)`.

## Who drives a real door?

Give each peer a separate [store][store]. Call `group.create` once.
Run these steps on the platform thread that opened the [register][driver].

1. Call `beginWrite` on A. Keep the request number in `step.started()`.
2. Send each packet in `step.outgoing()` to its `to()` peer. Deliver
   the body there with `receive(sender, bytes)` after checking the sender.
   Do this for every reply too. Keep serving other callers while A waits.
3. Return a receipt when `step.written()` names that request. A one-door
   register can finish in step 1. Reads finish through `step.read()`.

If time runs out before admission, the write never starts. Once the
request leaves, a timeout can mean a lost receipt. `retry()` resends the
same request. A busy peer rejects another caller. A crash loses the
pending request. Reopen the original disk and treat the outcome as unknown.
Another `beginWrite` can overwrite a later name.

What if Bob wants to write too? [Race two writers](./writers.md).

[example]: https://github.com/bringhurst/quorumkit/blob/master/api/cpp/examples/abd/sign.cpp
[driver]: https://github.com/bringhurst/quorumkit/blob/master/api/java/src/main/java/org/quorumkit/abd/Register.java
[store]: https://github.com/bringhurst/quorumkit/blob/master/api/java/src/main/java/org/quorumkit/abd/Store.java
