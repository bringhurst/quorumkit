---
sidebar_label: 'Java: Fenced locks'
---

# Ada's laptop wakes up

Ada gets the printer. Her laptop freezes just as she's about to click
Print. We wait half a minute, give Bo the printer and go for coffee.

A small fan starts up under Ada's desk.

Who knows that Ada has lost the printer? The service knows. Bo knows.
Let's see what Ada can still send.

## Give each worker a ticket

[Build the Java library](./first-order.md#open-for-business) and save
this as `Printer.java` in `api/java/`. Half a minute passes quickly on
a simulated clock.

```java
import java.time.Duration;
import org.quorumkit.coordination.Coordination;
import org.quorumkit.coordination.Tree;
import org.quorumkit.raft.Simulation;

void main() throws InterruptedException {
  var printShop = Simulation.group("press").voters("a", "b", "c").seed(42);
  var sessionIdleTimeout = Duration.ofSeconds(30);
  var acquisitionTimeout = Duration.ofSeconds(2);

  try (var cluster = printShop.open(Tree.stateMachine())) {
    var service = Coordination.serve(cluster, sessionIdleTimeout);

    try (var adaSession = Coordination.connect(service);
        var adaTicket = adaSession.fencedLock("/printer").acquire(acquisitionTimeout)) {
      // Ada's laptop freezes. The service sees no renewal between checks.
      service.expireIdleSessions(cluster.nowMillis());
      cluster.advanceTime(sessionIdleTimeout);
      service.expireIdleSessions(cluster.nowMillis());

      try (var boSession = Coordination.connect(service);
          var boTicket = boSession.fencedLock("/printer").acquire(acquisitionTimeout)) {
        // Ada still has her old number when the laptop wakes up.
        IO.println("Bo:  " + boTicket.fencingToken());
        IO.println("Ada: " + adaTicket.fencingToken());
      }
    }
  }
}
```

```sh
java --enable-native-access=ALL-UNNAMED -Djava.library.path=build/native \
  -cp build/libs/quorumkit-all.jar Printer.java
```

```text
Bo:  6
Ada: 3
```

Ada can still send 3! It's a number on her laptop. Nothing we do on
three other computers is going to erase it.

The number is the tree revision that created the ticket. Closing Ada's
session and opening Bo's took revisions 4 and 5. All we need from the
numbers is that the next owner gets a bigger one.

## Where does 6 go?

At the printer. Before Bo starts work, have the printer save 6 and
confirm that it did. Keep the largest number across restarts. Every
print job carries a number. Check that it equals the saved number in
the same transaction that accepts the job.

Now Ada's 3 fails. Move her job to just before the printer saves 6.
What happens? [Walk the two jobs through the printer](../recipes/fenced-work.md).
Even calling `adaTicket.isLive()` just before clicking Print would leave time
for Ada's laptop to freeze again.

## Why two clocks on the wall?

`acquisitionTimeout` gives us two seconds to get a ticket, check the
queue and wait for the person ahead of us. Withdrawing the ticket after
a timeout can take another trip to the service.

The thirty seconds in `sessionIdleTimeout` are how long the service
looks for signs of life. The first sweep notes Ada's last mutation.
The second sees the same number a full interval later and proposes
expiry. A renewal that gets in first saves her place. After a change of
leader, everyone gets a fresh interval.

In a running service, call `expireIdleSessions` regularly with elapsed
milliseconds from a monotonic clock. Call `renew()` before the idle
interval runs out, even while waiting for a lock. Reads and watches
don't renew a session.
Closing the ticket normally lets the next worker through right away.
Expiry handles the laptop that never comes back.

## Put the service on the network

Run `Tree.stateMachine()` on each replica. Pass a quick lookup of the current
leader to `Coordination.serve` in place of the simulation. The service
implements [Coordination.Endpoint](https://github.com/bringhurst/quorumkit/blob/master/api/java/src/main/java/org/quorumkit/coordination/Coordination.java).
A remote client needs only Java and an endpoint that carries one JSON
request and reply, passes on the remaining timeout and respects
interruption. Authenticate callers and restrict each to its own session.
Session numbers are public.

In a simulation, `Coordination.serve(cluster, sessionIdleTimeout)` shares
the voters' clock with its local sessions. If your test wraps the endpoint
to lose a reply, pass `cluster::nowMillis` as the second argument to
`Coordination.connect` so the client uses the same clock.

## Who's at the head of the line?

Try `boSession.election("/printer").campaign("Bo", acquisitionTimeout)`
in place of Bo's lock acquisition. Now
`boSession.election("/printer").leader()` can tell you his name.
A lock runs the same election with an empty name. Both use
`members` to register temporary children in creation order. Reserve a
directory for each queue.

This election picks the person who runs the press. The voters can elect
a new Raft leader halfway through Bo's print run. He keeps his ticket.

What if [two printers list the same address](./printer-directory.md)?
Drop a ping and see which ticket gets the warning.
