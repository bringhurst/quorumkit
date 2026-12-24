---
sidebar_label: Hand over the printer
---

# Ada's laptop wakes up

Ada gets the printer. Her laptop freezes just as she's about to click
Print. We wait half a minute, give Bo the printer and go for coffee.

A small fan starts up under Ada's desk.

Who knows that Ada has lost the printer? The service knows. Bo knows.
Let's see what Ada can still send.

## Give each worker a ticket

Save this as `Printer.java` and run
[`moon Printer.java`](./first-order.md#open-for-business). Half a minute
is mercifully short on a simulated clock.

```java
import java.time.Duration;
import org.quorumkit.*;
import org.quorumkit.coordination.*;

void main() throws InterruptedException {
    var plan = Simulation.group("press").voters("a", "b", "c").seed(42);
    var idle = Duration.ofSeconds(30);
    var wait = Duration.ofSeconds(2);

    try (var group = plan.open(Tree.machine())) {
        var service = Coordination.serve(group, idle);

        try (var ada = Coordination.connect(service);
             var first = ada.lock("/printer").acquire(wait)) {
            service.sweep(group.nowMillis());
            group.advance(idle);
            service.sweep(group.nowMillis());

            try (var bo = Coordination.connect(service);
                 var second = bo.lock("/printer").acquire(wait)) {
                IO.println("Bo:  " + second.fence());
                IO.println("Ada: " + first.fence());
            }
        }
    }
}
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
Even calling `first.live()` just before clicking Print would leave time
for Ada's laptop to freeze again.

## Why two clocks on the wall?

The two seconds in `acquire(wait)` are how long we're willing to stand
in line. Getting a ticket, checking the queue and waiting for the person
ahead of us all use that time. Withdrawing the ticket after a timeout
can take another trip to the service.

The thirty seconds in `serve(group, idle)` are how long the service
looks for signs of life. The first sweep notes Ada's last mutation.
The second sees the same number a full interval later and proposes
expiry. A renewal that gets in first saves her place. After a change of
leader, everyone gets a fresh interval.

In a running service, call `sweep` regularly with elapsed milliseconds
from a monotonic clock. Call `renew()` before the idle interval runs out,
even while waiting for a lock. Reads and watches don't renew a session.
Closing the ticket normally lets the next worker through right away.
Expiry handles the laptop that never comes back.

## Put the service on the network

Run `Tree.machine()` on each replica. Pass a quick lookup of the current
leader to `Coordination.serve` in place of the simulation. The service
implements [Coordination.Endpoint](https://github.com/bringhurst/quorumkit/blob/master/java/src/main/java/org/quorumkit/coordination/Coordination.java).
A remote client needs only Java and an endpoint that carries one JSON
request and reply, passes on the remaining timeout and respects
interruption. Authenticate callers and restrict each to its own session.
Session numbers are public.

## Who's at the head of the line?

Try `bo.election("/printer").campaign("Bo", wait)` in place of Bo's
lock acquisition. Now `bo.election("/printer").leader()` can tell you
his name. A lock runs the same election with an empty name. Both use
`members` to register temporary children in creation order. Reserve a
directory for each queue.

This election picks the person who runs the press. The voters can elect
a new Raft leader halfway through Bo's print run. He keeps his ticket.
