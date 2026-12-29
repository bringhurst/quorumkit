---
sidebar_label: 'Python: Crash the leader'
description: Lose a Raft leader between two payments. Use each receipt to read the fee book after replay in Python.
---

# Python: How much did the front desk collect?

Alice pays the National Goose Registry $3 for a certified copy of file
1042. The front desk prints her receipt and loses power. At the next
desk Bob pays $2 for a certificate stating that Dave is a person.

When the lights come back on, Alice hands you her receipt. What total
will you see if you look up the fee book with it? Try Bob's first.

Each of three voters starts at zero. `collect` adds one fee to one
voter's total. The string it returns goes on the receipt.

```python
"""The front desk lost power after Alice paid $3. Will it count Bob's $2?"""

from quorumkit import raft


def collect(total: int, fee: int) -> raft.Transition[int, str]:
    # Every voter runs this rule, including on replay. Print only in the caller.
    return raft.Transition(state=total + fee, result=f"Paid ${fee}")


with raft.Simulation(initial=0, commands=raft.INT64, apply=collect) as book:
    leader = book.wait_for_leader()
    alice = leader.submit(3)
    print(alice.result)
    print("Total:", leader.read_with_quorum())

    stopped = leader.crash()
    replacement = book.wait_for_leader()
    print("After the election:", replacement.read_with_quorum())

    bob = replacement.submit(2)
    desk = stopped.restart()
    print("After replay:", desk.read_at_least(bob.position))

    # Alice's position sets a minimum. It cannot rewind the fee book.
    print("With Alice's receipt:", desk.read_at_least(alice.position))
```

<span id="run-the-shop" />

## Run the example

Follow the [Python setup](./python.md#getting-started). From the repository root:

```sh
build/registry/bin/python api/python/examples/fees.py
```

```text
Paid $3
Total: 3
After the election: 3
After replay: 5
With Alice's receipt: 5
```

All three voters run in one process. Edit [fees.py][example] and repeat
the command to start again with empty disks.

<span id="follow-adas-receipt" />

## Follow Alice's receipt

The first desk to win an election gets Alice's $3. `submit(3)` waits
for that voter to apply the payment. `alice.result` tells her what she
paid. To see the whole book, ask the leader for a `read_with_quorum()`.
It checks with a fresh majority before answering.

Try moving the first `print` inside `collect`. How many receipts would
Alice get? Each voter runs `collect` when it applies the command. One of
them is about to run it again.

## Pull the plug

`crash()` leaves a handle to the stopped desk. The replacement leader
already knows about the $3. [How could a voter that missed it win an
election?](./index.md) Follow [the committed entry at index 7](./commit.md)
for the same argument with a longer log.

Bob's receipt gives us a later `position`. The front desk restarts with
its disk and a total of zero. `read_at_least(bob.position)` waits for it
to apply both payments. By the time you hand over Alice's receipt, the
book is already past her position. That explains the second `5`.
Neither lookup needs a fresh majority. Neither asks what the total was
at the time of payment.

## What if the receipt takes too long?

Start again. Give Alice one virtual millisecond:
`leader.submit(3, timeout_ms=1)`. Catch `raft.OutcomeUnknownError` and
ask for a quorum read. With the default seed of 42 you'll find her $3
in the book. Her deadline passed before the payment went through.

| What happened? | What can I do? |
| --- | --- |
| `TimeoutError` on a wait or read | Allow more virtual time. Check how many voters are running. |
| `raft.NotLeaderError` | The voter refused the call. Ask `book.wait_for_leader()` again. |
| `raft.OutcomeUnknownError` | The leader took the command. Check the request number before charging again. |
| `raft.ApplicationError` | The simulation stopped. Check the original exception in `__cause__` and replay the same calls. |

A total alone can't tell two $3 payments apart. See how to [remember a
request number](../java/retry.md). For a receipt that gives the previous
name, try [Bob's correction][correction].

## What does the simulation keep?

The [scheduler][scheduler] runs the Raft drivers and their [Lean rules][rules]
on one virtual clock. Every wait takes `timeout_ms` from 1 to 60,000.
The default is 10,000. Repeat the seed and calls to repeat the schedule.

Python applies commands on the opening thread. The fees here are signed
64-bit integers. Use `raft.UTF8` for names, `raft.BYTES` for raw bytes
or a `raft.Codec` with your own `encode` and `decode` functions. Each
encoded command can take up to 65,536 bytes.

Leaving the `with` block discards the network and in-memory disks.
For a live replica, [run one Python process per voter](./python.md#three-voters-in-separate-processes).
To read and write one value, [restart an ABD writer in Python](../abd/python.md).

[example]: https://github.com/bringhurst/quorumkit/blob/master/api/python/examples/fees.py
[correction]: https://github.com/bringhurst/quorumkit/blob/master/api/python/examples/correction.py
[scheduler]: https://github.com/bringhurst/quorumkit/blob/master/api/cpp/src/raft/simulation/schedule.cpp
[rules]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/Replica/Campaign.lean
