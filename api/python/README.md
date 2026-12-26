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
trusted library before importing `raft` or `abd`. Keep the Lean runtime
and `libquorumkit_raft_simulation` beside it. The wheel uses `ctypes`.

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
