# Which name can Bo take home?

Ada gets *Steve* to door C before the power fails. Bo reads B and C.
B still says *Moon*. Ask the [Rust sign](examples/sign.rs) which name
to copy. Now let B move on to *Shirley* before it answers the copy.
What will Bo print?

Use Rust 1.85 or later and the native SDK from this checkout. From the repository
root on Linux or macOS:

```sh
cmake -S . -B build -DBUILD_TESTING=OFF -DCMAKE_INSTALL_LIBDIR=lib
cmake --build build --parallel 4
cmake --install build --prefix "$PWD/build/sdk"
./api/rust/test.sh build/sdk/lib
```

The last line reads `Bo: Steve`. The script builds a separate shop from
the packaged crate and links it to `libquorumkit_native`. To run the
example directly, point the linker and loader at the SDK:

```sh
export LIBRARY_PATH="$PWD/build/sdk/lib"
export LD_LIBRARY_PATH="$LIBRARY_PATH"       # Linux
export DYLD_LIBRARY_PATH="$LIBRARY_PATH"  # macOS
cargo run --manifest-path api/rust/Cargo.toml --example sign
```

`quorumkit::abd` exposes the [register rules](https://github.com/bringhurst/quorumkit/blob/master/api/c/include/quorumkit/abd.h).
`Group::select` returns a peer number. Keep the corresponding tag and bytes
for the whole write-back. `Ok(None)` means wait for more reports.
`Group::acknowledged` returns `Ok(false)` until enough servers answer.
Try giving it C's answer twice. The result is `Err(Error::Invalid)`.

The example keeps its values in memory. A host must authenticate senders,
authorize writers and save request numbers, reservations and changes to
stable storage before sending. Follow the [Lean proof](https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ABD/History/Native.lean)
from the selected peer to the bytes Bo can copy. See the [ABD guide](https://quorumkit.org/docs/abd)
for the rest of the read.
