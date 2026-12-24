---
sidebar_label: Check two paths together
---

# We've had two Steves

Ada is drawing the cover of the lunar almanac. It says *Steve*, with a
little portrait of the customer who bought the name.

While she's drawing, Bo buys *Shirley*. Then somebody else buys *Steve*.
Ada checks the spelling one last time. Perfect!

Whose portrait is on the cover?

## Watch the sign

The art department needs two things: a way to notice a sale and a way
to say “approve this cover if the sale I saw is still the latest one.”
QuorumKit has a state machine for jobs like this. It's a tree of small
values, each with a path and a version.

We'll put the name at `/name` and the approved artwork at `/cover`.
Save this as `Cover.java` and run [`moon Cover.java`](./first-order.md#open-for-business).

```java
import java.time.Duration;
import org.quorumkit.*;
import org.quorumkit.coordination.*;

void main() throws InterruptedException {
    var plan = Simulation.group("art").voters("a", "b", "c").seed(42);
    var wait = Duration.ofSeconds(2);

    try (var group = plan.open(Tree.machine())) {
        var service = Coordination.serve(group, Duration.ofSeconds(30));

        try (var shop = Coordination.connect(service);
             var ada = Coordination.connect(service)) {
            var sign = shop.node("/name", Codec.utf8());
            sign.create("Steve");

            var name = ada.node("/name", Codec.utf8());
            var cover = ada.node("/cover", Codec.utf8());

            try (var changes = name.watch()) {
                var first = changes.next(wait).current().orElseThrow();

                sign.compareAndSet(first.version(), "Shirley");
                sign.compareAndSet(sign.read().version(), "Steve");

                var last = changes.next(wait).current().orElseThrow();
                IO.println(last.value());
                IO.println(ada.transaction()
                    .check(name, first.version())
                    .create(cover, "portrait-1")
                    .commit());
                IO.println(cover.find().isEmpty());
            }
        }
    }
}
```

```text
Steve
false
true
```

Where did Shirley go? The first `next` showed Ada the sign. By the time
she looked again, both sales had gone through. A watch shows the value
and child paths together at a tree revision. Each later `next` waits for
a newer revision. Even an edit to another path can wake you up.

## Approve the drawing

What if one more order comes in between `next` and `commit`? That's why
the version check lives **inside** the transaction. The replicas check
the version and create the cover in one log entry. The two Steves have
different versions, so the check fails and `/cover` never gets created.
Deleting and recreating `/name` would change its version too.

Draw the new customer. Change `first.version()` in `check` to
`last.version()` and the filename to `"portrait-2"`. Run it again. Now
the last two lines trade places.

## What if the reply goes missing?

`false` is an answer. Silence takes a little more work. Each connection
opens a session. A session sends one mutation at a time, and the tree
keeps its last reply. If the session becomes `SUSPENDED`, call `resume()`
on that session. It sends the same request number. You get the path of
the last successful edit, or an empty result for a failed comparison.
An expired session has lost that slot.

[CoordinationTest](https://github.com/bringhurst/quorumkit/blob/master/java/src/test/java/org/quorumkit/coordination/CoordinationTest.java)
loses a reply, takes a snapshot, kills the leader and recovers the path
on its successor.

We have one approved cover. We also have two people with their fingers
on the [Print button](./printer.md).
