---
sidebar_label: Python
description: Take two orders in a Python Raft simulation. Crash the leader between sales and check the till after replay.
---

# Python: Did the new cashier count Ada's $3?

Ada pays $3 to name the Moon *Steve*. The cashier prints her receipt
and loses power. Bo walks up to the next cashier with $2. When we plug
the first till back in, will it show $2, $3 or $5?

Give three Raft voters the same rule for a sale. `sell` returns the new
balance for the till and a separate result for the customer.

```python
"""Ada pays $3. Will the next leader remember the sale?"""

from quorumkit import raft


def sell(total: int, price: int) -> raft.Transition[int, str]:
    return raft.Transition(state=total + price, result=f"Paid ${price}")


with raft.Simulation(initial=0, commands=raft.INT64, apply=sell) as shop:
    leader = shop.wait_for_leader()
    ada = leader.submit(3)
    print(ada.result)
    print("Total:", leader.read_with_quorum())

    stopped = leader.crash()
    replacement = shop.wait_for_leader()
    print("After the election:", replacement.read_with_quorum())

    bo = replacement.submit(2)
    cashier = stopped.restart()
    print("After replay:", cashier.read_at_least(bo.position))
```

## Run the shop

Use Python 3.11 or later, `venv`, pip and the [native build tools](../how-to/build-and-test.md).
Build the native SDK and the Python package from the same checkout.
From the repository root on Linux or macOS:

```sh
cmake -S . -B build -DBUILD_TESTING=OFF -DCMAKE_INSTALL_LIBDIR=lib
cmake --build build --parallel 4
cmake --install build --prefix "$PWD/build/sdk"

python3 -m venv build/shop
build/shop/bin/python -m pip install ./api/python

if [[ $(uname) == Darwin ]]; then
  export QUORUMKIT_NATIVE="$PWD/build/sdk/lib/libquorumkit_native.dylib"
else
  export QUORUMKIT_NATIVE="$PWD/build/sdk/lib/libquorumkit_native.so"
fi

build/shop/bin/python api/python/examples/till.py
```

```text
Paid $3
Total: 3
After the election: 3
After replay: 5
```

Edit [till.py](https://github.com/bringhurst/quorumkit/blob/master/api/python/examples/till.py)
and repeat the last command. To run your own file, give its path to
`build/shop/bin/python`. Set `QUORUMKIT_NATIVE` to the absolute path of
the trusted library before importing `raft` or `abd`. Keep the Lean
runtime and both simulation libraries beside it.

## Follow Ada's receipt

The shop opens with three voters and a separate zero in each till.
`wait_for_leader()` runs the election. Give the winner Ada's $3 with
`submit(3)`. Raft orders the sale and each voter that applies it runs
`sell`. The leader puts the new total in its till and returns the result
on `ada`. That's where we get `Paid $3`.

The shop uses signed 64-bit prices. Use `raft.UTF8` for names, `raft.BYTES`
for raw bytes or a `raft.Codec` with your own `encode` and `decode` functions.
Each encoded command can take up to 65,536 bytes.

Print the receipt in the caller. A voter can run `sell` again during
recovery. Imagine putting the printer inside `sell`. How many receipts
would Ada get?

## Pull the plug

`crash()` saves a handle to the stopped cashier. Ask the shop for a new
leader and call `read_with_quorum()` on it. It checks with a fresh
majority. [Why does it know about Ada's sale?](./index.md)

Now take Bo's $2. His receipt has a `position` in the same log. Give
that position to the restarted voter. `read_at_least()` waits for it to
apply both sales. The voter can answer without a new quorum check. A
later sale can appear in the total too. Try reading through
`ada.position` just after the last print. You'll still get `5`.

## What if the receipt takes too long?

The simulation has one virtual clock. Every call that waits accepts
`timeout_ms` from 1 to 60,000. The default is 10,000. The same seed
and calls repeat the schedule. Try `leader.submit(3, timeout_ms=1)`
with the default seed of 42. Catch `raft.OutcomeUnknownError` and ask
for a quorum read. The order took effect after the deadline.

| What happened? | What can I do? |
| --- | --- |
| `TimeoutError` on a wait or read | Allow more virtual time. Check how many voters are running. |
| `raft.NotLeaderError` | The voter refused the call. Ask `shop.wait_for_leader()` again. |
| `raft.OutcomeUnknownError` | The leader took the order. Check the customer's order number before charging again. |
| `raft.ApplicationError` | The simulation stopped. Check the original exception in `__cause__` and replay the same calls. |

A total alone can't identify Ada's order. See how the [shop remembers a request number](../java/retry.md).
For a sale where the customer gets the old name, try [Bo's first rename](https://github.com/bringhurst/quorumkit/blob/master/api/python/examples/moon.py).

The [scheduler](https://github.com/bringhurst/quorumkit/blob/master/api/cpp/src/raft/simulation/schedule.cpp)
runs the Raft drivers and their [Lean rules](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/Replica/Campaign.lean).
Python runs the application on the thread that opened the shop. Closing
the shop discards its network and in-memory disks. For a live replica,
start with [the C++ driver](../reference/library.md). To read and write
one value, [restart an ABD writer in Python](../abd/python.md).
