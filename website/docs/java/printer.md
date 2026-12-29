---
sidebar_label: 'Java: Fenced locks'
---

# Alice's laptop wakes up

Alice has the [approved portrait of Steve](./cover.md) on her screen.
She clicks Print. The laptop freezes.

Half a minute later Bob takes over the press. He's about to print
10,000 copies of the Registry's annual report when a small fan starts
up under Alice's desk.

How many copies should we order paper for?

## Give each worker a ticket

[Build the Java library](./first-order.md#open-for-business) and save
this as `Printer.java` in `api/java/`. The simulation gives Alice the
lock on `/printer` and lets her session expire. Once Bob has the lock,
can Alice still read the number on her ticket?

```java
import java.time.Duration;
import org.quorumkit.coordination.Coordination;
import org.quorumkit.coordination.Tree;
import org.quorumkit.raft.Simulation;

void main() throws InterruptedException {
  var press = Simulation.group("press").voters("a", "b", "c").seed(42);
  var sessionIdleTimeout = Duration.ofSeconds(30);
  var acquisitionTimeout = Duration.ofSeconds(2);

  try (var cluster = press.open(Tree.stateMachine())) {
    var service = Coordination.serve(cluster, sessionIdleTimeout);

    try (var alice = Coordination.connect(service);
        var aliceTicket = alice.fencedLock("/printer").acquire(acquisitionTimeout)) {
      // The service sees no renewal while Alice's laptop is frozen.
      service.expireIdleSessions(cluster.nowMillis());
      cluster.advanceTime(sessionIdleTimeout);
      service.expireIdleSessions(cluster.nowMillis());

      try (var bob = Coordination.connect(service);
          var bobTicket = bob.fencedLock("/printer").acquire(acquisitionTimeout)) {
        // The old ticket lives on Alice's laptop even after the session expires.
        IO.println("Bob:   " + bobTicket.fencingToken());
        IO.println("Alice: " + aliceTicket.fencingToken());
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
Bob:   6
Alice: 3
```

Alice can still send 3. Expiring her session on three other computers
leaves that number on her laptop.

Each ticket carries the tree revision that created it. Closing Alice's
session and opening Bob's took revisions 4 and 5, so Bob gets 6. That
gives the printer a way to recognize work from a previous owner.

## Where does 6 go?

Bob waits for the printer to save 6 and confirm the save before he
starts work. The printer remembers the largest number across restarts.
It checks each job against that number in the same transaction that
accepts the job.

Once the printer has saved 6, Alice's 3 fails. What if her job arrived
one instant earlier? [Walk both jobs through the printer](../recipes/fenced-work.md)
before ordering the paper. Even a call to `aliceTicket.isLive()` just
before clicking Print leaves time for the laptop to freeze again.

## Why two clocks on the wall?

`acquisitionTimeout` gives us two seconds to get a ticket, check the
queue and wait for the person ahead of us. Withdrawing the ticket after
a timeout can take another trip to the service.

The thirty seconds in `sessionIdleTimeout` are how long the service
looks for signs of life. The first sweep notes Alice's last mutation.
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

Try `bob.election("/printer").campaign("Bob", acquisitionTimeout)`
in place of Bob's lock acquisition. Now
`bob.election("/printer").leader()` can tell you his name.
A lock runs the same election with an empty name. Both use
`members` to register temporary children in creation order. Reserve a
directory for each queue.

This election picks the person who runs the press. The voters can elect
a new Raft leader halfway through Bob's print run. He keeps his ticket.

The press has accepted Bob's job. Can it [print Steve on page 7](../zab/index.md)
before it inserts the page? If the press goes quiet, check [which
printer missed the ping](./printer-directory.md).
