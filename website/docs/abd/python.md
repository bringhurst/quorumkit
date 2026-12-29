---
sidebar_label: 'Python: Lose a receipt'
description: Time out a Python ABD write. Read through two doors after a power cut, then take the original writer offline.
---

# Can Bo read a write that timed out?

Ada paints *Steve* at the front door. The two side doors have lost
power. A hundred milliseconds later Ada gives up. Then the front door
goes dark too.

Bring back Ada's door and Bo's. What will Bo read? Turn off Ada's
door again. Can Charlie still find the name?

## Open three doors

Follow the [Python setup](../raft/python.md#run-the-shop). From the
checkout root, run [doors.py](https://github.com/bringhurst/quorumkit/blob/master/api/python/examples/doors.py)
with `build/registry/bin/python api/python/examples/doors.py`.

```python
"""Ada lost her receipt. Can Bo still read Steve?"""

from quorumkit import abd

with abd.Simulation(initial="Moon", values=abd.UTF8, writer=0) as shop:
    ada, bo, charlie = shop.doors
    bo.crash()
    charlie.crash()

    try:
        ada.write("Steve", timeout_ms=100)
    except abd.WriteUnknownError:
        print("Ada got no receipt")

    ada.crash()
    ada.restart()
    bo.restart()
    print("Bo:", bo.read())

    ada.crash()
    charlie.restart()
    print("Charlie:", charlie.read())
```

```text
Ada got no receipt
Bo: Steve
Charlie: Steve
```

## Where did Charlie get Steve?

`writer=0` gives Ada the paint. Her door saves Steve before sending
anything. A receipt needs a second door. When neither side door answers,
`write` raises `abd.WriteUnknownError`.

The crash loses Ada's call. Her disk still says Steve. Bo reads through
his door and Ada's. His [second trip](./index.md#try-both-trips) leaves
Steve on both disks. Now Charlie can find Steve at Bo's door. To see
the tag too, replace `bo.read()` with `bo.read_with_tag()`.

## What if B changes the name before replying?

Bo picks Steve from C's reply. B saves Steve, then gets another order
for Shirley. What happens if B replies with Shirley's tag?

Run `./api/python/test.sh build/sdk/lib` to test the installed wheel.
Find `tag, name = doors[source]` in [sign.py](https://github.com/bringhurst/quorumkit/blob/master/api/python/examples/sign.py).
Bo keeps that pair through the second trip. `Group.acknowledged` checks
whether B and C saved that tag or a later one. Give B the initial tag
in its answer. Why does that raise `ValueError`?

## Can Ada still get a receipt?

Try leaving Ada online. Catch `abd.WriteUnknownError as error`, restart
Bo's door and call `error.pending.wait()`. That gives Ada's original
write time to reach Bo. A second `write` starts a new operation and
could overwrite a later name.

| What happened? | What can I do? |
| --- | --- |
| `abd.ReadTimeoutError` | Reconnect a majority and call `error.pending.wait()` for the same read. |
| `abd.WriteUnknownError` | The write can still take effect. Wait again while the door has the call. |
| `abd.BusyError` | The door refused another call. Wait for the first one. |
| `PermissionError` | Take the write to the designated writer. |
| `ValueError` on `wait()` | Check the timeout. A crash or a newer call at this door also ends the old call. |

## What if Bo has paint too?

Set `writer="all"`. Start `left = ada.begin_write("Steve")` and
`right = bo.begin_write("Shirley")` with all three doors open. Ask
for `left.wait()` and `right.wait()`. Both can get receipts. With the
default seed of 42, both tags have counter one. Bo's writer number
breaks the tie. Try `seed=0`. Which writer saw the other's paint
before choosing a number?

The [native simulator](https://github.com/bringhurst/quorumkit/blob/master/api/cpp/src/abd/simulation.cpp)
runs the [Lean peer](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ABD/Replica.lean)
at each door. Waiting moves the whole shop's virtual clock. Set the
timeout from 1 to 60,000 milliseconds. The default is 10,000. Repeat the calls
and seed to repeat the packet delays. Keep the shop on the thread that
opened it. Leaving the `with` block discards the disks.

[Read the proof](./history.md) to see why the answer survives the loss of
one door. For a live register, the host must authenticate senders and
keep the [latest disk image](./c.md#can-a-one-door-shop-reply-right-away)
through a restart.

## The disk wrote Steve and reported an error. Now what?

Run [reopen.py](https://github.com/bringhurst/quorumkit/blob/master/api/python/examples/reopen.py)
with `build/registry/bin/python api/python/examples/reopen.py`. This shop
has one door. Its first save creates the register. The second saves
Steve, then raises an error. Can Ada print a receipt? What will Bo read?

The [register](https://github.com/bringhurst/quorumkit/blob/master/api/python/src/quorumkit/abd/_register.py)
waits for `Store.save` before it returns the packets and any receipt.
The error stops the peer. Ada gets `abd.SaveError`. Bo reopens the
same disk and reads Steve. Move the error above `super().save(image)`
to lose the change. Bo now reads Moon. Try both cuts in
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

To run the two halves of a read yourself, try
`build/registry/bin/python api/python/examples/sign.py`. In [sign.py](https://github.com/bringhurst/quorumkit/blob/master/api/python/examples/sign.py),
`Group.select` returns `None` until a majority answers. Keep the selected
peer's tag and bytes together. `Group.acknowledged` checks the replies
to that copy. What happens if B has already saved a later name?
