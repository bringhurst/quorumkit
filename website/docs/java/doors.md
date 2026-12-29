---
sidebar_label: 'Java: Keep two doors open'
description: Read and write the inspection board on two live Java peers. Lose a route, close a peer and reopen its store.
---

# Who answers while Bob waits?

Two noticeboards at the National Goose Registry say Gale. Alice puts
up Steve and Bob reads it. Then Alice goes home, taking her door off the
network. Bob has just enough time to ask for Shirley.

His deadline is zero. Does the request spend a number? Which name will
Alice see when she reopens her door?

Each door has its own [client]. While Bob waits on a virtual thread,
the client's platform thread can still answer packets, save the sign
and retry a missing request.

[Build the Java library](./first-order.md#open-for-business) and save
this as `Doors.java` in `api/java/`.

```java
import java.time.Duration;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.Executors;
import java.util.concurrent.TimeoutException;
import org.quorumkit.abd.Abd;
import org.quorumkit.abd.Store;
import org.quorumkit.machine.Codec;
import org.quorumkit.transport.Transport;

record Address(String group, int door) {}

// Both doors share this route table. A packet to a closed door gets lost.
class Routes implements Transport {
  final ConcurrentHashMap<Address, Receiver> doors = new ConcurrentHashMap<>();

  public Registration bind(String group, int door, Receiver receiver) {
    var address = new Address(group, door);
    if (doors.putIfAbsent(address, receiver) != null) {
      throw new IllegalStateException("Door already open");
    }

    // A late close must leave the next owner of the same address alone.
    return () -> doors.remove(address, receiver);
  }

  public void send(String group, int sender, int destination, byte[] packet) {
    var door = doors.get(new Address(group, destination));
    if (door != null) {
      door.receive(sender, packet);
    }
  }
}

void main() throws Exception {
  var routes = new Routes();
  var sign = Abd.multiWriter("boards", 2);
  var names = Codec.utf8();
  var disk = Store.inMemory();

  try (var bob = sign.createClient(1, Store.inMemory(), "Gale", names, routes);
      var callers = Executors.newVirtualThreadPerTaskExecutor()) {
    try (var alice = sign.createClient(0, disk, "Gale", names, routes)) {
      var receipt = alice.write("Steve");
      IO.println(receipt.tag());
      IO.println(callers.submit(() -> bob.read()).get());
    }

    // Alice has closed her route. A write that starts now would need her reply.
    try {
      bob.write("Shirley", Duration.ZERO);
    } catch (TimeoutException expired) {
      IO.println("No time to start");
    }

    // Gale identifies the original register. The latest name comes from disk.
    try (var back = sign.reopenClient(0, disk, "Gale", names, routes)) {
      IO.println(back.read());
    }
  }
}
```

```sh
java --enable-native-access=ALL-UNNAMED -Djava.library.path=build/native \
  -cp build/libs/quorumkit-all.jar Doors.java
```

```text
Tag[counter=1, writer=0]
Steve
No time to start
Steve
```

## Did the write start?

Change `Duration.ZERO` to `Duration.ofSeconds(1)`. Bob can now reserve a
request number. The other door is shut. Both doors need to answer in a
group of two. Expect `WriteUnknownException`. Catch it separately. Open
Alice's door again and Bob can finish the same request on his next retry.
A second write could spend a new number and replace somebody else's name.

| What the caller sees | What happened |
| --- | --- |
| `TimeoutException` on a write | The deadline passed before admission. |
| `RejectedExecutionException` | The door is busy. The new call never started. |
| `WriteUnknownException` | The peer admitted a write and the caller lost its answer. |
| `InterruptedWriteException` | The caller left after admission. The write can still finish. |
| `WriteReceipt` | A majority acknowledged the request. Another writer may already have replaced the name. |

`readWithTag()` gives Bob the version too. An interrupted read can still
finish its write-back. Each call allows five seconds by default. Pass a
`Duration` to spend the time left in a larger operation. The client
preserves the interrupt flag. A caller can leave during a slow save.
Closing waits for that save to finish.

## What does the host own?

`Routes` trusts the two callers in this process. A real [transport]
authenticates the sender. Bind each group and door once. Return promptly
from `send`. A full queue can drop a packet. Each door accepts up to 128
queued events and one local caller. Its timer retries every 50 ms.

Closing Alice's client removes only her route. Bob keeps his platform
thread and his own disk. Give each door a separate [file store][store]
for recovery across processes. Keep the store open until the client has
closed. Use `createClient` once, then `reopenClient` on the same disk.
The in-memory stores here live only for this run.

Give `FileStore` a private, existing directory with working file locks,
atomic rename and directory sync. Leave the lock file in place. A failed
save stops the peer. Reopen the latest complete image with the original
group, initial bytes and encoding. Keep the door offline if that image
is lost. A second copy of the disk could spend the same number twice.

To choose each packet and crash point yourself, [run the sign on a
virtual clock](./sign.md).

[client]: https://github.com/bringhurst/quorumkit/blob/master/api/java/src/main/java/org/quorumkit/abd/Client.java
[transport]: https://github.com/bringhurst/quorumkit/blob/master/api/java/src/main/java/org/quorumkit/transport/Transport.java
[store]: https://github.com/bringhurst/quorumkit/blob/master/api/java/src/main/java/org/quorumkit/abd/FileStore.java
