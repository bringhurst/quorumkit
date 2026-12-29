---
sidebar_label: 'Java: Open two cashiers'
---

# Who answers when the front desk closes?

Alice files request 7 for Steve at the front desk. Desk A charges the
$100 fund a dollar and closes. Bob takes his request for Shirley to B.
Can B issue a receipt while A is closed? Can it find Alice's receipt
when A opens again?

Give each desk a [client]. Its thread serves packets while the caller
waits. Send requests to one desk at a time. The first starts a ballot.
Later requests at the same desk can share that ballot.

Save this as `Cashiers.java` in `api/java/`. Follow the
[Java setup](./correction.md#getting-started). The examples JAR
contains the [till] and the [network] that connects both desks.

```sh
./gradlew build
java --enable-native-access=ALL-UNNAMED -Djava.library.path=build/native \
    -cp build/libs/quorumkit-all.jar:build/libs/quorumkit-examples.jar Cashiers.java
```

```java
import java.time.Duration;
import java.util.concurrent.TimeoutException;
import org.quorumkit.paxos.Journal;
import org.quorumkit.paxos.Paxos;
import org.quorumkit.registry.RegistryNetwork;
import org.quorumkit.registry.Till;
import org.quorumkit.registry.Till.Receipt;
import org.quorumkit.registry.Till.Request;

void main() throws Exception {
  var book = Paxos.majority("fees", 2);
  var counter = new RegistryNetwork();
  var disk = Journal.memory();
  var alice = new Request("Alice", 7, "Steve");
  var bob = new Request("Bob", 3, "Shirley");

  try (var b = book.createClient(1, Journal.memory(), Till.machine(), counter)) {
    try (var a = book.createClient(0, disk, Till.machine(), counter)) {
      IO.println(a.submit(alice));
    }

    try {
      b.submit(bob, Duration.ofMillis(200));
    } catch (TimeoutException expired) {
      IO.println("Bob's request never started");
    }

    // Give A its own journal back. An empty one would forget the vote for Alice.
    try (var back = book.reopenClient(0, disk, Till.machine(), counter)) {
      IO.println(back.submit(bob));
      if (b.submit(alice) instanceof Receipt copy) {
        IO.println("Alice's receipt: $" + copy.balance());
      }
      IO.println("In the fund: $" + b.readWithQuorum().balance());
    }
  }
}
```

```text
Receipt[request=Request[applicant=Alice, number=7, name=Steve], balance=99]
Bob's request never started
Receipt[request=Request[applicant=Bob, number=3, name=Shirley], balance=98]
Alice's receipt: $99
In the fund: $98
```

<span id="when-did-the-order-start" />

## When did the request start?

B needed both promises. A was gone. The deadline expired before B could
submit Bob's request. Opening A's original store lets the pair work again.
A takes a fresh ballot and recovers the log. B later takes over and
[finds Alice's receipt](./retry.md). The [read marker](./balance.md)
puts the last question after both charges.

What if A had already saved its vote for Bob before the line went dead?
[Drop the reply][test] after B saves the second vote. Bob can leave with
an `OutcomeUnknownException` and the fund can still be down a dollar.
Keep the same applicant, request number and spelling on a retry. The till
records each charge and its answer together.

| Result of `submit` | What the applicant knows |
| --- | --- |
| `Till.Result` | The till applied the matching command and returned a receipt or refusal. |
| `TimeoutException` or plain `InterruptedException` | The request never entered the log on this attempt. |
| `RejectedExecutionException` | The cashier already has a caller. |
| `LimitException` | No ballot or slot was available. |
| `OutcomeUnknownException` or `InterruptedOrderException` | The request may still take effect. |

Calls allow five seconds by default. Pass a `Duration` to spend the time
left at checkout. The client preserves the interrupt flag. Closing it
wakes a waiting caller and waits for the disk. The host keeps the store
and the network. For a restart across processes, give each voter a private
directory on a durable local disk. Pass `Journal.directory(path)` when
creating the client. Use the same directory on every restart.

## What keeps the line moving?

The client waits 50 ms for the first promises. Each new prepare replaces
the ballot. Double the wait up to five seconds to give late replies a
chance. Once the request has a slot, retry missing votes and decisions
in batches of up to 256 slots or 1 MiB, one batch every 50 ms.

## Who gets the next reply?

B stops in the middle of a disk write. A sends 513 copies of the request.
C asks B for a promise. When the disk wakes up, how many copies will B
handle before it answers C?

[Stop the disk][test] after B starts saving the first vote. A can fill
its share of the slot queue with 512 more packets. C's request goes
into a separate recovery queue. B finishes the vote, answers C, then
returns to A's queue. A's old ballot now falls short of B's promise.

The owner alternates between the queues whenever both have work. Each
queue stops at the first limit it reaches. A full queue refuses the
packet. The sender can retry.

| Queue | Packets per sender | Total packets | Total encoded bytes |
| --- | ---: | ---: | --- |
| Accepts, decisions and replies | 512 | 16,128 | 16 MiB |
| Prepare, preemption and recovery | 2 | 126 | One maximum full-log promise |

[Named voting sets](./grid.md) add up to 1,019 bytes per packet.
The recovery queue includes that space for one maximum promise.
Use `group.packetLimit()` to size a receive buffer for one packet.

Call `b.inbox().slots()` or `b.inbox().recovery()` to see the current
and peak packet and byte counts. `refused()` counts drops for lack of
room. `lastResume()` measures the time from the first such drop until
the owner next takes a packet from that queue. [Try it with a clock you
control][inbox]. A [checkpoint group](./checkpoint.md) has room for two
pages of 256 votes from each voter in its recovery queue.

Each new promise or vote appends a batch. A checkpoint or a full
segment starts a new base. A takeover can save a promise and reissue
votes in one call. If you implement [Journal.Storage][journal], finish
each save in sequence before releasing any packet or applying a command.
[Follow a vote through a power cut](../paxos/power.md).

A slow disk, two cashiers competing for the ballot or loss of a quorum
can cost a caller its deadline. To choose when each packet arrives,
[drive the steps](./lost-receipt.md).

[journal]: https://github.com/bringhurst/quorumkit/blob/master/api/java/src/main/java/org/quorumkit/paxos/Journal.java

[inbox]: https://github.com/bringhurst/quorumkit/blob/master/api/java/src/test/java/org/quorumkit/paxos/InboxTest.java
[client]: https://github.com/bringhurst/quorumkit/blob/master/api/java/src/main/java/org/quorumkit/paxos/Client.java
[till]: https://github.com/bringhurst/quorumkit/blob/master/api/java/examples/org/quorumkit/registry/Till.java
[network]: https://github.com/bringhurst/quorumkit/blob/master/api/java/examples/org/quorumkit/registry/RegistryNetwork.java
[test]: https://github.com/bringhurst/quorumkit/blob/master/api/java/src/test/java/org/quorumkit/paxos/ClientTest.java
