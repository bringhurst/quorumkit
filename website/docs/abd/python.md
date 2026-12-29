---
sidebar_label: 'Python: Lose a receipt'
description: Time out a Python ABD write. Read through two doors after a power cut, then take the original writer offline.
---

# Can Bob read a write that timed out?

The notice at each door of the Registry says Gale is next for inspection.
Alice changes the front board to Steve while both side doors are without
power. A hundred milliseconds pass without a receipt.

Then the front door goes dark too.

Bring back Alice's door and Bob's. What will Bob read? Turn off Alice's
door again. Can Carol still find the name?

## Open three doors

Follow the [Python setup](../raft/python.md#getting-started). From the
checkout root, run [doors.py](https://github.com/bringhurst/quorumkit/blob/master/api/python/examples/doors.py)
with `build/registry/bin/python api/python/examples/doors.py`.

```python
"""Alice updates one inspection board. How can Carol read Steve without it?"""

from quorumkit import abd

with abd.Simulation(initial="Gale", values=abd.UTF8, writer=0) as boards:
    alice, bob, carol = boards.doors

    # Without a second board, Alice can save Steve only on her own disk.
    bob.crash()
    carol.crash()

    try:
        alice.write("Steve", timeout_ms=100)
    except abd.WriteUnknownError:
        print("Alice got no receipt")

    # The lights go out at the front desk. Only the disk remembers Steve.
    alice.crash()
    alice.restart()
    bob.restart()
    print("Bob:", bob.read())

    # The front desk closes again. Carol has to ask Bob's desk for help.
    alice.crash()
    carol.restart()
    print("Carol:", carol.read())
```

```text
Alice got no receipt
Bob: Steve
Carol: Steve
```

<span id="where-did-charlie-get-steve" />

## Where did Carol get Steve?

`writer=0` gives Alice the paint. Her door saves Steve before sending
anything. A receipt needs a second door. When neither side door answers,
`write` raises `abd.WriteUnknownError`.

The crash loses Alice's call. Her disk still says Steve. Bob reads through
his door and Alice's. His [second trip](./index.md#try-both-trips) leaves
Steve on both disks. Now Carol can find Steve at Bob's door. To see
the tag too, replace `bob.read()` with `bob.read_with_tag()`.

## What if B changes the name before replying?

Try a different morning. Bob picks Steve from C's reply. B saves Steve
just before Alice posts Shirley. What if B replies with Shirley's tag?

Run `./api/python/test.sh build/sdk/lib` to test the installed wheel.
Find `tag, name = doors[source]` in [sign.py](https://github.com/bringhurst/quorumkit/blob/master/api/python/examples/sign.py).
Bob keeps that pair through the second trip. `Group.acknowledged` checks
whether B and C saved that tag or a later one. Give B the initial tag
in its answer. Why does that raise `ValueError`?

<span id="can-ada-still-get-a-receipt" />

## Can Alice still get a receipt?

Try leaving Alice online. Catch `abd.WriteUnknownError as error`, restart
Bob's door and call `error.pending.wait()`. That gives Alice's original
write time to reach Bob. A second `write` starts a new operation and
could overwrite a later name.

| What happened? | What can I do? |
| --- | --- |
| `abd.ReadTimeoutError` | Reconnect a majority and call `error.pending.wait()` for the same read. |
| `abd.WriteUnknownError` | The write can still take effect. Wait again while the door has the call. |
| `abd.BusyError` | The door refused another call. Wait for the first one. |
| `PermissionError` | Take the write to the designated writer. |
| `ValueError` on `wait()` | Check the timeout. A crash or a newer call at this door also ends the old call. |

<span id="what-if-bo-has-paint-too" />

## What if Bob has paint too?

Set `writer="all"`. Start `left = alice.begin_write("Steve")` and
`right = bob.begin_write("Shirley")` with all three doors open. Ask
for `left.wait()` and `right.wait()`. Both can get receipts. With the
default seed of 42, both tags have counter one. Bob's writer number
breaks the tie. Try `seed=0`. Which writer saw the other's paint
before choosing a number?

The [native simulator](https://github.com/bringhurst/quorumkit/blob/master/api/cpp/src/abd/simulation.cpp)
runs the [Lean peer](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ABD/Replica.lean)
at each door. Waiting moves the whole simulation's virtual clock. Set the
timeout from 1 to 60,000 milliseconds. The default is 10,000. Repeat the calls
and seed to repeat the packet delays. Keep the simulation on the thread that
opened it. Leaving the `with` block discards the disks.

[Read the proof](./history.md) to see why the answer survives the loss of
one door. For a live register, the host must authenticate senders and
keep the [latest disk image](./c.md#can-a-one-door-register-reply-right-away)
through a restart.

## The disk wrote Steve and reported an error. Now what?

Run [reopen.py](https://github.com/bringhurst/quorumkit/blob/master/api/python/examples/reopen.py)
with `build/registry/bin/python api/python/examples/reopen.py`. This register
has one door. Its first save creates the register. The second saves
Steve, then raises an error. Can Alice print a receipt? What will Bob read?

The [register](https://github.com/bringhurst/quorumkit/blob/master/api/python/src/quorumkit/abd/_register.py)
waits for `Store.save` before it returns the packets and any receipt.
The error stops the peer. Alice gets `abd.SaveError`. Bob reopens the
same disk and reads Steve. Move the error above `super().save(image)`
to lose the change. Bob now reads Gale. Try both cuts in
[the register tests](https://github.com/bringhurst/quorumkit/blob/master/api/python/tests/test_register.py).

Use `Options.create` once on an empty store. After a crash, use
`Options.reopen` with the same identity, writer policy, encoding and
initial bytes. A missing or damaged image keeps the peer offline.
The [recovery proof](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ABD/History/Records.lean)
assumes the store returns the latest complete image. Give one host
exclusive access to each disk. Keep the register on its opening thread.
`MemoryStore` loses its contents on process exit.

For several doors, send each packet in `step.outgoing` to `packet.to`.
Pass the authenticated sender number and `packet.data` to `receive`.
Process the returned step the same way. Match `step.completed.request`
to the call's `started` field when an answer arrives. Call `retry` to
repeat the pending request.

To try the two halves of Bob's read yourself, run
`build/registry/bin/python api/python/examples/sign.py`. It prints `Steve`.
Now give `Group.select` only B's reply. Can Bob even start his second trip?
