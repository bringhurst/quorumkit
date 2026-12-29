---
sidebar_label: 'Java: Read the sign twice'
description: Lose every packet from a writer and watch two Java readers recover the name.
---

# Who painted the second sign?

Ada changes the name of the Moon to *Steve*. She gets as far as saving
it at door A. We lose every packet she sends to B and C.

Bo reads through B and A. Then A shuts down. Charlie reads through C
and B. Will the two readers agree?

[Build the Java library](./first-order.md#open-for-business) and save
this as `Sign.java` in `api/java/`.

```java
import java.io.IOException;
import org.quorumkit.abd.Abd;
import org.quorumkit.machine.Codec;

void main() throws IOException {
  var group = Abd.singleWriter("moon-sign", 3, 0);

  try (var shop = group.simulate("Moon", Codec.utf8())) {
    shop.isolate(0);
    var ada = shop.beginWrite(0, "Steve");
    shop.drain();
    IO.println("Receipt: " + shop.receipt(ada).isPresent());
    shop.crash(0);

    shop.restart(0);
    shop.healNetwork();
    shop.isolate(2);
    IO.println("Bo: " + shop.read(1));
    shop.drain();

    shop.crash(0);
    shop.healNetwork();
    IO.println("Charlie: " + shop.read(2));
  }
}
```

```sh
java --enable-native-access=ALL-UNNAMED -Djava.library.path=build/native \
  -cp build/libs/quorumkit-all.jar Sign.java
```

```text
Receipt: false
Bo: Steve
Charlie: Steve
```

Door C still said *Moon* when Bo went home. Try printing
`shop.status(2).local()` before the second crash. Its counter is zero.
Bo left *Steve* at B during [his second trip](../abd/index.md).
That's where Charlie finds it. The [C++ sign][example] runs the same day.

## How long do we wait?

`shop.write(0, "Steve")` runs the deliveries for us and returns a
`WriteReceipt` when a majority answers. Try it on the isolated writer.
The queue empties first. The simulation throws `PendingException`.
Call `request()` on the exception, heal the network, call `shop.retry(0)`
and `shop.drain()`, then check `shop.receipt(request)`.

Each run has its own clock. `deliverNext()` moves it to the next packet.
`trace()` shows which packets got through. For a version with the answer,
ask for `shop.readWithTag(2)`.

## Who drives a real door?

Give each peer a separate [store][store]. Call `group.create` once.
Run these steps on the platform thread that opened the [register][driver].

1. Call `beginWrite` on A. Keep the request number in `step.started()`.
2. Send each packet in `step.outgoing()` to its `to()` peer. Deliver
   the body there with `receive(sender, bytes)` after checking the sender.
   Do this for every reply too. Keep serving other callers while A waits.
3. Return a receipt when `step.written()` names that request. A one-door
   shop can finish in step 1. Reads finish through `step.read()`.

If time runs out before admission, the write never starts. Once the
request leaves, a timeout can mean a lost receipt. `retry()` resends the
same request. A busy peer rejects another caller. A crash loses the
pending request. Reopen the original disk and treat the outcome as unknown.
Another `beginWrite` can overwrite a later name.

What if Bo wants to write too? [Race two writers](./writers.md).

[example]: https://github.com/bringhurst/quorumkit/blob/master/api/cpp/examples/abd/sign.cpp
[driver]: https://github.com/bringhurst/quorumkit/blob/master/api/java/src/main/java/org/quorumkit/abd/Register.java
[store]: https://github.com/bringhurst/quorumkit/blob/master/api/java/src/main/java/org/quorumkit/abd/Store.java
