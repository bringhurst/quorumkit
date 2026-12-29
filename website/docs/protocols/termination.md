---
sidebar_label: Termination detection
description: Try to shut down the Registry press with a job in flight. Compare Dijkstra's colored token, Safra's counters, Dijkstra–Scholten signals, credit and distributed snapshots.
---

# Can we unplug the printer?

It's closing time at the National Goose Registry. The editor has stopped
accepting changes to the annual report. Three computers are finishing
the cover, and each can send work to either of the others.

You're responsible for turning off the printer. You ask A, B and C in
turn whether they're busy. All three say no.

Bob has one question before you touch the switch. Could all three
answers be true and someone still be working?

## The moving job

| Time | What you see | What you miss |
| --- | --- | --- |
| 17:00 | A is idle. | C is drawing the cover. |
| 17:01 | B is idle. | C sends the finished drawing to B for lettering. |
| 17:02 | C is idle. | B is picking a font. |

At 17:01 you asked B just **before** C handed it the drawing. Even if
the handoff takes no time at all, the job can slip past your checks.

**Termination detection** asks when we can safely announce a fact about
the whole computation. Every worker must be passive and no work can be
in flight. A passive worker can wake only on receipt of work. Probes
and replies used by the detector don't count as work.

Under these rules, once the job is done it stays done. If Alice can
email us another correction at midnight, we need a rule for closing
submissions first.

## Pass a token around a ring

[Dijkstra, Feijen and van Gasteren][dfg] start with instantaneous
handoffs. Arrange a **probe** in a ring:

```text
A → B → C → A
```

The token follows the arrows. The drawing can travel in either direction.
A worker holds the token while busy and forwards it when passive.

Try the schedule above. B has already passed the token to C when C
hands work back to B. How could we leave a warning for A?

Use the simpler coloring rule at the end of [EWD 840][dfg], rule 1′:

1. A starts a tour white and sends a white token.
2. A worker that sends work colors itself black.
3. A black worker turns the token black before forwarding it. Each
   worker resets its own color to white when it passes the token.
4. On return, A waits until passive. If A and the token are both white,
   A can declare termination. Otherwise A starts another tour.

C sends the cover, turns black and eventually passes a black token
home. We spend another lap. That warning can cost us an unnecessary
trip even if B has finished by then. Better than a blank cover.

Why does the paper's original rule 1 let some senders stay white? Draw
the token's path. Which way could C send work so that the token still
has to visit the recipient?

## Put the drawing in the mail

Now a handoff can take a minute. C mails the cover to B and turns
black. The first tour sees the warning. A second tour sees three white,
passive workers. The envelope is still in the mail.

[Safra's algorithm, as recorded by Dijkstra in EWD 998][safra], adds
an integer to each worker. Start at zero. Add one for each work message
sent and subtract one for each received.

| Moment | A | B | C | Sum |
| --- | ---: | ---: | ---: | ---: |
| C has sent the drawing | 0 | 0 | 1 | 1 |
| B has received it | 0 | −1 | 1 | 0 |

At any one instant the sum counts messages in flight. A tour samples
those counters at **different** instants. That's the very mistake we
made at 17:01.

Safra keeps a color as well. In this version **receiving** work turns
a worker black. A starts each tour white with a white token carrying
zero. B and C each wait until passive, add their counter to the token
and pass on any black mark before resetting their color. They never
reset the counters when the token passes.

To announce success A must be passive and white, get a white token back
and find that the collected sum plus A's own counter is zero. A failed
test calls for another tour.

Try delivering the envelope just before B sees the token, then just
after. In the first case B reports the receipt with a black mark. In
the second, the tour still counts the outstanding send from C.

## Three other ways to find the last job

| Who keeps track of the work? | What do we wait for? |
| --- | --- |
| **On the work paths.** [Dijkstra–Scholten][ds] starts with one outside request that spreads through the workers. | Each work message incurs a signal owed in the reverse direction. A worker keeps a return path to its parent while it still has obligations. Follow the last signal back to the initiator. |
| **In the budget.** [Huang's credit scheme][credit] starts with a fixed weight. | Split credit when sending work. Passive workers return credit to the controller. If every active worker and outstanding job needs positive credit, recovering the entire budget accounts for them all. |
| **In a snapshot.** [Chandy–Lamport][snapshot] records worker states and channel contents. | In the original reliable FIFO model, markers delimit which messages belong to the snapshot. Look for passive workers **and** empty work channels in that consistent picture. |

[Mattern's survey of detection algorithms][mattern] is a good next
stop. Try classifying each algorithm by where it accounts for an
envelope between send and receipt.

## What if B crashes?

These examples assume the workers keep taking steps and the messages
we rely on arrive exactly once, eventually. A lost token can stall a
ring. A lost drawing can leave credit missing forever. A [SWIM
suspicion](./membership.md) gives us no way to tell whether B printed
the cover before it stopped answering.

We can use [consensus](./index.md) to choose who takes over B's jobs.
We still need a record of which jobs exist and which ones finished.

One last ring to compare: Dijkstra's [self-stabilizing ring][stabilize]
asks how to recover legitimate behavior from an arbitrary initial state.
[Ring Paxos](./paxos.md#where-do-the-packets-go) routes agreement
traffic. The colored ring above detects the end of a computation. All
three drawings fit on the same napkin.

Try the Registry's closing procedure once more with the last two
entries from the mail room:

> 17:06. All three clerks reported empty trays.
>
> 17:07. The post arrived.

[dfg]: https://www.cs.utexas.edu/~EWD/ewd08xx/EWD840.PDF
[safra]: https://www.cs.utexas.edu/~EWD/ewd09xx/EWD998.PDF
[ds]: https://www.cs.utexas.edu/~EWD/transcriptions/EWD06xx/EWD684.html
[credit]: https://doi.org/10.1109/ICDCS.1989.37933
[snapshot]: https://lamport.azurewebsites.net/pubs/chandy.pdf
[mattern]: https://doi.org/10.1007/BF01782776
[stabilize]: https://doi.org/10.1145/361179.361202
