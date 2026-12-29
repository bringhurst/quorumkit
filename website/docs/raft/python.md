---
sidebar_label: Python
description: Run one Raft voter in a Python simulation and three voters in separate Python processes.
---

import RaftSdk from '@site/src/components/RaftSdk.mdx'
import VoterKeys from '@site/src/components/VoterKeys.mdx'
import StopVoters from '@site/src/components/StopVoters.mdx'

# Python: Rename the Moon with Raft

Ada pays to rename the Moon *Steve*. She wants the old name on her
receipt. Everyone walking past the shop wants to see the new name.
Which one should the cashier keep?

## Getting started {#run-the-shop}

<RaftSdk />

Use Python 3.11 or newer with `venv` and pip. Install the Python package
from the same checkout. Keep this shell open at the repository root:

```sh
python3 -m venv build/shop
build/shop/bin/python -m pip install ./api/python

if [[ $(uname) == Darwin ]]; then
  export QUORUMKIT_NATIVE="$PWD/build/sdk/lib/libquorumkit_native.dylib"
else
  export QUORUMKIT_NATIVE="$PWD/build/sdk/lib/libquorumkit_native.so"
fi
```

Set `QUORUMKIT_NATIVE` to the absolute path of the trusted library
before importing `raft`, `abd` or `swim`. Keep the SDK libraries together.

## One voter on one machine

[one.py][one] gives one voter a log in memory and a virtual clock.
`rename` returns both names. Which one will `submit` return?

```python
"""What was the Moon called before Steve?"""

from quorumkit import raft


def rename(old: str, new: str) -> raft.Transition[str, str]:
    return raft.Transition(state=new, result=old)


with raft.Simulation(
    voters=1, initial="Moon", commands=raft.UTF8, apply=rename
) as shop:
    leader = shop.wait_for_leader()
    print("Before:", leader.submit("Steve").result)
    print("After:", leader.read_with_quorum())
```

```sh
build/shop/bin/python api/python/examples/one.py
```

```text
Before: Moon
After: Steve
```

One vote wins the election here. The leader commits and applies Ada's
order before returning a receipt. The old name goes on the receipt.
The new name stays in the shop. Try a second sale before the read.
What will the second receipt say?

## Three voters in separate processes

Now give each cashier a sign, a disk and a copy of [peer.py][peer].
The leader proposes one change. How will the other two find out?

```python
"""Can all three cashiers see Steve?"""

import sys
from dataclasses import dataclass
from pathlib import Path

from quorumkit import raft


@dataclass
class Sign:
    name: str = "Moon"

    def rename(self, order: raft.Entry) -> None:
        self.name = order.data.decode()


local, directory, keys, running = sys.argv[1:]
sign = Sign()

with raft.Peer(
    "moon", local, directory, bootstrap=["a", "b", "c"], apply=sign.rename
) as peer:
    peer.connect(keys, timeout_ms=500)

    proposed = False
    while sign.name == "Moon":
        # A failed start can leave this voter waiting for a majority.
        if not Path(running).exists():
            raise SystemExit("stopped before the rename")

        status = peer.status
        if status.leader_ready and not proposed:
            peer.propose(status.term, b"Steve")
            proposed = True

        peer.step()

    print(f"{local}: {sign.name}", flush=True)

    while Path(running).exists():
        peer.step(50)
```

<VoterKeys />

```sh
build/shop/bin/python -I api/python/examples/peer.py a "$shop/log-a" "$shop/a" "$shop/running" & a=$!
build/shop/bin/python -I api/python/examples/peer.py b "$shop/log-b" "$shop/b" "$shop/running" & b=$!
build/shop/bin/python -I api/python/examples/peer.py c "$shop/log-c" "$shop/c" "$shop/running" & c=$!
```

```text
a: Steve
b: Steve
c: Steve
```

`peer.step()` waits for a message or a Raft timer. The leader needs
a second voter to commit the change. Each `Peer` calls `sign.rename`
when it learns the order committed. `step(50)` lets the voter check for
shutdown every 50 ms. Leaving the `with` block closes the listener and log.

<StopVoters />

## Add a fourth voter

How many replies does the leader need for the next sale? With three
voters, the leader needs one other vote. With four, it needs two.

[Enroll D](./processes.md#give-b-a-vote) before opening the listeners.
Use `join_as_learner=True` for D's first `Peer`. Give D its own log,
connect it and keep calling `step`.

1. On the leader, start `read = peer.read_membership(peer.status.term)`.
   Call `view = peer.check_membership(read)` after each step. Wait for
   a view and check `view.stable` and `view.voters` before approval.
2. Start `change = peer.add_voter("d", view)`. Keep stepping until
   `peer.check_change(change)` returns a `VoterReceipt`. Save its
   `group` and `position`. The index names the final voter entry.
3. To remove D, get a new view and pass it to `peer.remove_voter("d", view)`.
   Keep D running until you have the removal receipt.

A new read replaces the old ticket. You can keep the view across reads.
After `StaleMembershipError`, check the plan against a fresh view. After
`OutcomeUnknownError` or a timeout, the change can still commit. Ask the
current leader who votes before taking another step in the plan.

## Can we lose B too?

C is down. We plan to add D and then remove C. When can B stop for
maintenance? Try [both joint changes](./changing-voters.md#can-we-afford-another-failure)
with A, B and D available.

```python
"""C is down. When can the shop afford to lose one more voter?"""

from quorumkit.raft import Voters

three = ["a", "b", "c"]
four = [*three, "d"]
up = ["a", "b", "d"]

adding = Voters(four, old_voters=three)
removing = Voters(up, old_voters=four)

print("Adding D:", adding.can_lose(up, 1))
print("Removing C:", removing.can_lose(up, 1))
print("After removal:", Voters(up).can_lose(up, 1))
```

```sh
build/shop/bin/python api/python/examples/outages.py
```

```text
Adding D: False
Removing C: False
After removal: True
```

Both changes need three votes on the four-voter list. Wait for the
removal receipt before stopping B. A and D can then form a majority.

`can_lose` runs the [Lean rule][margin] in the default SDK. Pass zero
to check the names on hand. Each voter counts once per list. The check
assumes the survivors can communicate and vote. It contacts no peers.

## Host a voter

`propose` returns a log position. To issue a receipt, match its term,
index and command bytes in `apply`. A proposal can still commit after
you lose contact with the leader. Give each sale an [order number](../java/retry.md)
before retrying it.

Keep the [peer][driver] on one thread. [Enroll the voter](./processes.md#connect-a-voter-over-tls)
and call `connect` before the first event. Give each exchange enough time
for a handshake, a disk write and a reply.

For a custom transport, skip `connect` and `step`. Call `tick` by `status.deadline_ms`.
Send each request from `take_requests()` over an authenticated channel.
Pass the sender from that channel to `receive` or `complete`. Use an
empty reply on timeout. [Follow one packet](./processes.md#follow-one-packet)
to see why B checks the sender.

Pass `bootstrap` once for a new voter. To recover, start from the initial
state and open the same directory without `bootstrap`. If you save
snapshots, pass `restore` to load the state through the saved position.
Replay can run `apply` again. Keep printing and other I/O outside it.
A failed callback stops the voter. Fix the cause before reopening.

<span id="follow-adas-receipt" />
<span id="pull-the-plug" />
<span id="what-if-the-receipt-takes-too-long" />

What if the cashier loses power between sales? [Crash the leader and
replay the till](./python-replay.md) or [give Ada one millisecond](./python-replay.md#what-if-the-receipt-takes-too-long).
For a single value, [restart an ABD writer](../abd/python.md).
To check on a silent printer, [run two SWIM detectors](../swim/python.md).

[margin]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/Configuration.lean
[one]: https://github.com/bringhurst/quorumkit/blob/master/api/python/examples/one.py
[peer]: https://github.com/bringhurst/quorumkit/blob/master/api/python/examples/peer.py
[driver]: https://github.com/bringhurst/quorumkit/blob/master/api/python/src/quorumkit/_live.py
