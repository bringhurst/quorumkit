---
sidebar_label: Python
description: Run one Raft voter in a Python simulation and three voters in separate Python processes.
---

import RaftSdk from '@site/src/components/RaftSdk.mdx'
import VoterKeys from '@site/src/components/VoterKeys.mdx'
import StopVoters from '@site/src/components/StopVoters.mdx'

# Python: Correct a Registry entry with Raft

Dave has asked the National Goose Registry to correct file 1042.
He inspected the goose. His name belongs in the next box.

Alice changes the name from Dave to Steve. Can the same call tell
her what to put in the box marked “Previous name”?

<span id="run-the-shop" />

## Getting started

<RaftSdk />

Install [uv](https://docs.astral.sh/uv/getting-started/installation/).
Use it to create an environment with Python 3.11 or newer and install the
package from the same checkout. Run these commands from the repository root:

```sh
uv venv --python '>=3.11' build/registry
uv pip install --python build/registry/bin/python ./api/python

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
The whole file here is a string. When the voter calls `rename`, it has
both names in hand. Which one will `submit` return?

```python
"""Which name did Alice replace on file 1042?"""

from quorumkit import raft


def rename(old: str, new: str) -> raft.Transition[str, str]:
    return raft.Transition(state=new, result=old)


with raft.Simulation(
    voters=1, initial="Dave", commands=raft.UTF8, apply=rename
) as registry:
    leader = registry.wait_for_leader()

    print("Before:", leader.submit("Steve").result)
    print("After:", leader.read_with_quorum())
```

```sh
build/registry/bin/python api/python/examples/one.py
```

```text
Before: Dave
After: Steve
```

One vote wins the election here. Once the leader commits the correction,
it applies `rename`. The `result` goes back to Alice, who can now write
Dave in the box. The next read gets the new `state`, Steve.

Try submitting *Shirley* just before the read. Which name does the
second call return?

## Three voters in separate processes

Now give each voter a sign, a disk and a copy of [peer.py][peer].
Only the leader proposes the correction. When can the other two take
Dave's name down?

```python
"""When does each voter see the correction to Steve?"""

import sys
from dataclasses import dataclass
from pathlib import Path

from quorumkit import raft


@dataclass
class Sign:
    name: str = "Dave"

    def rename(self, entry: raft.Entry) -> None:
        self.name = entry.data.decode()


local, directory, keys, running = sys.argv[1:]
sign = Sign()

with raft.Peer(
    "registry", local, directory, bootstrap=["a", "b", "c"], apply=sign.rename
) as peer:
    peer.connect(keys, timeout_ms=500)

    proposed = False
    while sign.name == "Dave":
        # A failed start can leave this voter waiting for a majority.
        if not Path(running).exists():
            raise SystemExit("stopped before the rename")

        status = peer.status
        if status.leader_ready and not proposed:
            peer.propose(status.term, b"Steve")
            proposed = True

        peer.step()

    print(f"{local}: {sign.name}", flush=True)

    # The other offices may still need this voter to learn the commit.
    while Path(running).exists():
        peer.step(50)
```

<VoterKeys />

```sh
build/registry/bin/python -I api/python/examples/peer.py a "$registry/log-a" "$registry/a" "$registry/running" & a=$!
build/registry/bin/python -I api/python/examples/peer.py b "$registry/log-b" "$registry/b" "$registry/running" & b=$!
build/registry/bin/python -I api/python/examples/peer.py c "$registry/log-c" "$registry/c" "$registry/running" & c=$!
```

```text
a: Steve
b: Steve
c: Steve
```

`peer.step()` waits for a message or a Raft timer. The leader needs
a second voter to commit the change. Each `Peer` calls `sign.rename`
when it learns the change committed. `step(50)` lets the voter check for
shutdown every 50 ms. Leaving the `with` block closes the listener and log.

<StopVoters />

## Add a fourth voter

How many replies will the next correction take? The leader needs one
other voter in a group of three and two in a group of four.

[Enroll D](./processes.md#give-b-a-vote) before opening the listeners.
Use `join_as_learner=True` for D's first `Peer`. Give D its own log,
connect it and keep calling `step`.

1. On the leader, start `read = peer.read_membership(peer.status.term)`.
   Call `view = peer.check_membership(read)` after each step. Wait for
   a view and check `view.stable` and `view.voters` before approval.
2. Start `change = peer.add_voter("d", view)`. Keep stepping until
   `peer.check_change(change)` returns a `CommitPosition`. Save it as
   `added`. The index names the final voter entry. Keep driving D until
   `d.has_applied(added)` tells you D has applied the new list.
3. To remove D, get a new view and pass it to `peer.remove_voter("d", view)`.
   Keep D running until the leader confirms the removal.

A new read replaces the old ticket. You can keep the view across reads.
After `StaleMembershipError`, check the plan against a fresh view. After
`OutcomeUnknownError` or a timeout, the change can still commit. Ask the
current leader who votes before taking another step in the plan.

## Can we lose B too?

C is down. We plan to add D and then remove C. When can B stop for
maintenance? Try [both joint changes](./changing-voters.md#can-we-afford-another-failure)
with A, B and D available.

```python
"""C is down. When can the Registry afford to lose one more voter?"""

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
build/registry/bin/python api/python/examples/outages.py
```

```text
Adding D: False
Removing C: False
After removal: True
```

Both changes need three votes on the four-voter list. Wait for the
leader to confirm C's removal before stopping B. A and D can then form
a majority.

`can_lose` runs the [Lean rule][margin] in the default SDK. Pass zero
to check the names on hand. Each voter counts once per list. The check
assumes the survivors can communicate and vote. It contacts no peers.

## Host a voter

`propose` returns a log position. Before replying to Alice, match the
term, index and command bytes in `apply`. A proposal can still commit after
you lose contact with the leader. Give each request a [number](../java/retry.md)
that stays the same on a retry.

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

Can a voter that still lists Dave as a goose [win the next election](./index.md)?
Try a failure at the Registry's fee counter. [Crash the leader and replay
two payments](./python-replay.md) or [give Alice one millisecond](./python-replay.md#what-if-the-receipt-takes-too-long).
For a single value, [restart an ABD writer](../abd/python.md).
To check on a silent printer, [run two SWIM detectors](../swim/python.md).

[margin]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/Configuration.lean
[one]: https://github.com/bringhurst/quorumkit/blob/master/api/python/examples/one.py
[peer]: https://github.com/bringhurst/quorumkit/blob/master/api/python/examples/peer.py
[driver]: https://github.com/bringhurst/quorumkit/blob/master/api/python/src/quorumkit/_live.py
