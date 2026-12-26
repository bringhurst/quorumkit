# Will the next cashier remember Ada's $3?

Open a three-voter Raft shop. Each voter starts with an empty till.
The `sell` rule adds the price to the till and gives the customer a
receipt. What will the next leader count after a crash?

```python
from quorumkit import raft


def sell(total: int, price: int) -> raft.Transition[int, str]:
    return raft.Transition(state=total + price, result=f"Paid ${price}")


with raft.Simulation(initial=0, commands=raft.INT64, apply=sell) as shop:
    leader = shop.wait_for_leader()
    ada = leader.submit(3)
    print(ada.result)

    stopped = leader.crash()
    replacement = shop.wait_for_leader()
    print(replacement.read_with_quorum())
```

Expect `Paid $3` and `3`. [Take Bo's order](examples/till.py) and use
`stopped.restart()` to bring back the first voter. His receipt tells it
how far to replay. The [Python walkthrough](https://quorumkit.org/docs/raft/python)
shows how to read through a receipt and what to do if one goes missing.

## Run the shop

Use Python 3.11 or later with `venv` and pip. Build the native SDK and
the wheel from the same checkout. On Linux or macOS start at the root:

```sh
cmake -S . -B build -DBUILD_TESTING=OFF -DCMAKE_INSTALL_LIBDIR=lib
cmake --build build --parallel 4
cmake --install build --prefix "$PWD/build/sdk"
./api/python/test.sh build/sdk/lib
```

To change the orders and try again in your own environment:

```sh
python3 -m venv build/shop
build/shop/bin/python -m pip install ./api/python
export QUORUMKIT_NATIVE="$PWD/build/sdk/lib/libquorumkit_native.so"
build/shop/bin/python api/python/examples/till.py
```

On macOS use `libquorumkit_native.dylib`. Set an absolute path to a
trusted library before importing `raft` or `abd`. Keep the Lean runtime,
`libquorumkit_raft_simulation` and `libquorumkit_abd_simulation` beside
it. The wheel uses `ctypes`.

## What goes in the log?

The till uses signed 64-bit prices. [Sell a name](examples/moon.py) with
`raft.UTF8` or pass raw bytes with `raft.BYTES`. For your own command,
give `raft.Codec` an `encode` function and its inverse `decode`. Each
command can take up to 65,536 bytes. Keep `sell` deterministic. Every
voter runs it, including a restarted voter replaying the log.

Use the simulation on the thread that entered the `with` block. Each
wait takes up to 10,000 virtual milliseconds by default. A timed out
sale raises `raft.OutcomeUnknownError`. Check the order before retrying.
The voters and their in-memory disks live until the block ends.

## What happens to a write after a timeout?

Run [the three doors](examples/doors.py) with
`build/shop/bin/python api/python/examples/doors.py`. Two doors lose
power before Ada writes Steve. Ada gets no receipt. Bring two doors
back. What name will Bo read?

```python
from quorumkit import abd

with abd.Simulation(initial="Moon", values=abd.UTF8, writer=0) as shop:
    ada, bo, charlie = shop.doors
    bo.crash()
    charlie.crash()

    try:
        ada.write("Steve", timeout_ms=100)
    except abd.WriteUnknownError as error:
        bo.restart()
        print(error.pending.wait().tag)

    print(bo.read())
```

Here Ada stays online. She can wait for the original write and get
`Tag(counter=1, writer=0)`. Bo reads `Steve`. [Crash Ada too](https://quorumkit.org/docs/abd/python)
to see how Bo can finish the write. Set `writer="all"` to let every
door write. Start two calls with `begin_write` and ask each for its
receipt with `wait()`.

## Did the disk save Steve?

Use `abd.Options` to run a peer with your own storage and network.
Try a group of one first. How far does a single `begin_write` get?

```python
from quorumkit import abd

sign = abd.Options(name=b"sign", peers=1, writer=0, initial=b"Moon")
disk = abd.MemoryStore()

with sign.create(0, disk) as ada:
    sale = ada.begin_write(b"Steve")
    print(sale.completed)

with sign.reopen(0, disk) as bo:
    answer = bo.begin_read().completed
    if isinstance(answer, abd.ReadResult):
        print(answer.value.decode())
```

Ada gets a `WriteReceipt` in the first step. Bo reads Steve. Now run
`build/shop/bin/python api/python/examples/reopen.py`. The [test disk](examples/reopen.py)
raises after saving Steve. Ada gets `abd.SaveError`. The original
exception is in `__cause__`. The peer stops and Bo can reopen it.

In a larger group, send each `step.outgoing` packet to `packet.to`.
Give the receiver the authenticated sender number and `packet.data`
with `receive`. Process the step it returns the same way. Match a
completion's `request` to the call's `started` field. `retry` repeats
the same request. Check `status.pending` for the local call.

Keep one `abd.Store` per peer. Protect the latest `Image` and its
generation from rollback. Publish them together on stable storage
before `save` returns. `MemoryStore` lasts only for this process.

## Which name can Bo take home?

Run `build/shop/bin/python api/python/examples/sign.py` to see what
happens with one [ABD register](https://quorumkit.org/docs/abd).
Ada gets *Steve* to C before the power fails. Bo asks B and C for the
name. B still says *Moon*. In [the Python sign](examples/sign.py), B
gets a later order for *Shirley* before it replies to the write-back.
What will Bo print?

`Group.select` returns a peer number or `None` if Bo still needs replies.
Hold on to the selected tag and bytes. Send that pair to the servers.
`Group.acknowledged` returns `False` until enough servers answer. Try
passing B's answer twice. A duplicate raises `ValueError`. Stop on a
`ConflictError` for mismatched bytes or `OverflowError` for an exhausted
counter.

The example keeps both replies in memory. A host must authenticate the
sender, authorize writers and save counters, request numbers and server
changes to stable storage before sending. See the [proof that Bo copies the right bytes](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ABD/History/Native.lean).
