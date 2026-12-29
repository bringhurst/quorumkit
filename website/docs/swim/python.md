---
sidebar_label: Python
description: Lose a ping to the upstairs printer. Run two SWIM detectors in Python and compare their suspicion timers.
---

# Python: When does B start waiting?

The front desk A suspects the upstairs printer C at 10 ms. Desk B
hears about it at 16 ms. Each desk gives C 20 ms to refute the
suspicion. When does B's timer run out?

Run [two detectors][example] in one Python process. The program sets both
clocks in milliseconds and drops the first ping. No printer runs here.

## Give the desks a clock

Follow the [Python setup](../raft/python.md#getting-started) for the build
tools, Python 3.11 or newer and the `build/registry` virtual environment.
Build the SDK with SWIM enabled. Run these commands from the repository
root:

```sh
cmake -S . -B build/swim -DQUORUMKIT_BUILD_SWIM=ON
cmake --build build/swim
cmake --install build/swim --prefix "$PWD/build/swim-sdk"

if [[ $(uname) == Darwin ]]; then
  export QUORUMKIT_NATIVE="$PWD/build/swim-sdk/lib/libquorumkit_native.dylib"
else
  export QUORUMKIT_NATIVE="$PWD/build/swim-sdk/lib/libquorumkit_native.so"
fi
```

A and B start with the same report about C. Watch the second ping.
Which parts of A's view reach B?

```python
"""When will each desk stop waiting for the printer?"""

from quorumkit import swim

settings = swim.Settings(wait=3, period=10, grace=20, copies=3, room=2)
front = swim.Report(1, 0, swim.Health.ALIVE)
back = swim.Report(2, 0, swim.Health.ALIVE)
printer = swim.Report(3, 7, swim.Health.ALIVE)

with (
    swim.Detector(
        1, boot=4, now=0, others=[back, printer], settings=settings
    ) as a,
    swim.Detector(
        2, boot=5, now=0, others=[front, printer], settings=settings
    ) as b,
):
    # Drop the ping. Only the front desk has seen a miss at 10 ms.
    lost = a.probe(0, 3)
    waiting = a.timeout(3, lost.timers[0])
    miss = a.timeout(10, waiting.timers[0])
    print("A suspects C at", miss.changes[0].observed_at)

    # B starts its own 20 ms wait when the news reaches it on this ping.
    ping = a.probe(10, 2)
    reply = b.receive(16, 1, ping.outgoing[0].data)
    answer = a.receive(17, 2, reply.outgoing[0].data)
    print("B suspects C at", reply.changes[0].observed_at)

    print("A's alarm:", answer.timers[0].due)
    print("B's alarm:", reply.timers[0].due)
```

```sh
build/registry/bin/python api/python/examples/printer.py
```

```text
A suspects C at 10
B suspects C at 16
A's alarm: 30
B's alarm: 36
```

The ping tells B that A joined and that A suspects C at incarnation 7.
The [packet](./wire.md) carries no clock readings. B starts its own
timer when it first hears the suspicion. B's reply finishes
A's probe of B. To clear the suspicion, A needs a report that C is
alive at a higher incarnation.

Try delivering the same ping to B again at 19 ms. Check `b.last_step`.
The second copy changes no rows. B still plans to wake up at 36 ms.
What if C [answers with incarnation 8](./reports.md) before then?

## Use your own event loop

Open, use and close each [detector][binding] in a `with` block on one
thread. Pass up to 512 distinct remote IDs from trusted discovery. The
IDs stay fixed for the life of the detector. Read `last_step` on entry
for the starting rows and timers.

- Use a monotone clock per observer. Pass the time you handle each event.
  Pick a live or suspected subject once per period. To let B help A try C,
  use `a.probe(now, 3, helpers=[2])`. Pick up to 16 distinct helpers.
- Send or drop each packet once. Check the route, protect the entire
  datagram and pass the authenticated sender to `receive`. Give probes
  their own queue and limit its size and send rate. Allow up to 1,143
  bytes per packet. Agree on `room` across peers. Each report gets at
  most `copies` sends, including losses.
- Replace the complete timer set. Pass the original token to `timeout`.
  A late wake can finish a probe after its deadline. Check `result` for
  the start time, deadline, observation time and outcome. A step with no
  completed probe has `result=None`.
- Apply `changes` to the observer's local view. Pass trusted updates to
  `notice`. On orderly departure publish `LEFT` at the last local
  `incarnation` through discovery and close. Use fresh node and boot
  numbers on restart. Keep departed rows while old reports can arrive.

Each step owns its bytes and rows. A refused event leaves `last_step`
intact. Pass `bytes` for packets and unsigned 64-bit integers for IDs,
times and counts. A wrong field type raises `TypeError`. Invalid events raise
`ValueError`. Stop on `OverflowError` or if you lose track of which
calls succeeded. The default SDK raises `RuntimeError` when you try to
create a detector.

The [C API][api] runs the [Lean detector][rules]. The [proof][proof]
connects each successful native call to that detector's step. SWIM
assumes honest peers. A miss can point to a lost packet or a slow
observer. It gives neither desk permission to remove a voter.

[example]: https://github.com/bringhurst/quorumkit/blob/master/api/python/examples/printer.py
[binding]: https://github.com/bringhurst/quorumkit/blob/master/api/python/src/quorumkit/swim.py
[api]: https://github.com/bringhurst/quorumkit/blob/master/api/c/include/quorumkit/swim.h
[rules]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SWIM/Detector.lean
[proof]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SWIM/History/Native.lean
