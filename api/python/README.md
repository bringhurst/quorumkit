# Which name can Bo take home?

Ada gets *Steve* to C before the power fails. Bo asks B and C for the
name. B still says *Moon*. In [the Python sign](examples/sign.py), B
gets a later order for *Shirley* before it replies to the write-back.
What will Bo print?

Use Python 3.11 or later with `venv` and pip. Build the native SDK and
the wheel from the same checkout. On Linux or macOS start at the root:

```sh
cmake -S . -B build -DBUILD_TESTING=OFF -DCMAKE_INSTALL_LIBDIR=lib
cmake --build build --parallel 4
cmake --install build --prefix "$PWD/build/sdk"
./api/python/test.sh build/sdk/lib
```

The last line reads `Bo: Steve`. To run it again in your own environment:

```sh
python3 -m venv build/shop
build/shop/bin/python -m pip install ./api/python
export QUORUMKIT_NATIVE="$PWD/build/sdk/lib/libquorumkit_native.so"
build/shop/bin/python api/python/examples/sign.py
```

On macOS use `libquorumkit_native.dylib`. Choose the absolute path to a
trusted library before importing `quorumkit.abd`. The wheel uses `ctypes`.
The SDK includes the Lean runtime.

`Group.select` returns a peer number or `None` if Bo still needs replies.
Hold on to the selected tag and bytes. Send that pair to the servers.
`Group.acknowledged` returns `False` until enough servers answer. Try
passing B's answer twice. A duplicate raises `ValueError`. Stop on a
`ConflictError` for mismatched bytes or `OverflowError` for an exhausted
counter.

The example keeps both replies in memory. A host must authenticate the
sender, authorize writers and save counters, request numbers and server
changes to stable storage before sending. See the [ABD guide](https://quorumkit.org/docs/abd)
and the [proof that Bo copies the right bytes](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ABD/History/Native.lean).
