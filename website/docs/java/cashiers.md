---
sidebar_label: Open two cashiers
---

# Who answers when A goes home?

Ada hands A order 7. A charges the club a dollar and goes home. Bo asks
B to ring up another sale. Can B do it alone? Can B find Ada's old
receipt once A comes back?

Give each cashier a [client]. It keeps serving packets on its own thread
while a customer waits. Send orders to one cashier at a time. The first
order there starts a ballot. Further orders can use the same ballot.

Save this as `Cashiers.java` in `java/`. Use the [same tools](./first-order.md#open-for-business)
as before. The build puts the [till] and [shop network][network] with
their tests.

```sh
./gradlew build
java --enable-native-access=ALL-UNNAMED -Djava.library.path=build/native \
    -cp build/libs/quorumkit-all.jar:build/classes/java/test Cashiers.java
```

```java
import java.time.Duration;
import java.util.concurrent.TimeoutException;
import org.quorumkit.paxos.Paxos;
import org.quorumkit.paxos.Store;
import org.quorumkit.shop.ShopNetwork;
import org.quorumkit.shop.Till;
import org.quorumkit.shop.Till.Order;
import org.quorumkit.shop.Till.Receipt;

void main() throws Exception {
  var shop = Paxos.majority("club", 2);
  var counter = new ShopNetwork();
  var disk = Store.memory();
  var ada = new Order("Ada", 7, "Steve");
  var bo = new Order("Bo", 3, "Shirley");

  try (var b = shop.createClient(1, Store.memory(), Till.machine(), counter)) {
    try (var a = shop.createClient(0, disk, Till.machine(), counter)) {
      IO.println(a.submit(ada));
    }

    try {
      b.submit(bo, Duration.ofMillis(200));
    } catch (TimeoutException expired) {
      IO.println("Bo's order never started");
    }

    try (var back = shop.reopenClient(0, disk, Till.machine(), counter)) {
      IO.println(back.submit(bo));
      if (b.submit(ada) instanceof Receipt copy) {
        IO.println("Ada's receipt: $" + copy.balance());
      }
      IO.println("In the till: $" + b.readWithQuorum().balance());
    }
  }
}
```

```text
Receipt[order=Order[customer=Ada, number=7, name=Steve], balance=99]
Bo's order never started
Receipt[order=Order[customer=Bo, number=3, name=Shirley], balance=98]
Ada's receipt: $99
In the till: $98
```

## When did the order start?

B needed both promises. A was gone. The deadline expired before B could
submit Bo's order. Opening A's original store lets the pair work again.
A takes a fresh ballot and recovers the log. B later takes over and
[finds Ada's receipt](./retry.md). The [read marker](./balance.md)
puts the last question after both sales.

What if A had already saved its vote for Bo before the line went dead?
[Drop the reply][test] after B saves the second vote. Bo can leave with
an `OutcomeUnknownException` and the club can still owe a dollar.
Keep the same customer, order number and spelling on a retry. The till
records each sale and its answer together.

| Result of `submit` | What the customer knows |
| --- | --- |
| `Till.Result` | The till applied the matching command and returned a receipt or refusal. |
| `TimeoutException` or plain `InterruptedException` | The order never entered the log on this attempt. |
| `RejectedExecutionException` | The cashier already has a caller. |
| `LimitException` | No ballot or slot was available. |
| `OutcomeUnknownException` or `InterruptedOrderException` | The order may still take effect. |

Calls allow five seconds by default. Pass a `Duration` to spend the time
left at checkout. The client preserves the interrupt flag. Closing it
wakes a waiting caller and waits for the disk. The host keeps the store
and the network. Use `Store.file(path)` on a durable local disk for a
restart across processes.

## What keeps the line moving?

The client waits 50 ms for the first promises. Each new prepare replaces
the ballot. Double the wait up to five seconds to give late replies a
chance. Once the order has a slot, retry missing votes and decisions
in batches of up to 256 slots or 1 MiB, one batch every 50 ms. The
inbox can hold one reply per slot
from 63 other voters. It also limits the total bytes to the size of one
full-log promise. A [checkpoint group](./checkpoint.md) can fit a page
of 256 votes from each voter in that space. A full inbox drops packets.

Keep the groups small. Every voter rewrites its image. A slow disk, two
cashiers competing for the ballot or loss of a quorum can cost a caller
its deadline. For control of each delivery, [drive the steps](./lost-receipt.md).

[client]: https://github.com/bringhurst/quorumkit/blob/master/java/src/main/java/org/quorumkit/paxos/Client.java
[till]: https://github.com/bringhurst/quorumkit/blob/master/java/examples/org/quorumkit/shop/Till.java
[network]: https://github.com/bringhurst/quorumkit/blob/master/java/examples/org/quorumkit/shop/ShopNetwork.java
[test]: https://github.com/bringhurst/quorumkit/blob/master/java/src/test/java/org/quorumkit/paxos/ClientTest.java
