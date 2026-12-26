# Does the SDK work on somebody else's computer?

The shop passes its tests on your laptop. It even wins an election.
Then somebody installs your SDK on a clean machine and discovers that
the library needs a file you forgot to ship.

Let's be that somebody before we send out the release. We'll make an
archive, move it away from the build tree, and build a client using
only what we unpack.

[Build](./build-and-test.md) from a clean checkout. Record the commit,
tree, platform, compiler, and dependency versions. In particular, the
braft shim and its host must agree on brpc and protobuf.

```sh
package=$(mktemp -d)
(
  set -e
  cmake --install build --prefix "$package/stage"
  cd "$package"
  tar -czf quorumkit-sdk.tar.gz -C stage .
  cmake -E sha256sum quorumkit-sdk.tar.gz > quorumkit-sdk.tar.gz.sha256
)
```

Copy the archive and checksum to a clean directory and set `package`
to that directory. Check the bytes before unpacking so a damaged copy
can't send us looking for a packaging bug:

```sh
(
  set -e
  cd "$package"
  cmake -E sha256sum quorumkit-sdk.tar.gz > archive.sha256
  cmp quorumkit-sdk.tar.gz.sha256 archive.sha256
  mkdir relocated
  tar -xzf quorumkit-sdk.tar.gz -C relocated
)
```

Now build a client. Use a new build directory. CMake has an excellent
memory for paths you'd rather it forgot.

```sh
cmake -S tests/install -B "$package/consumer" \
  -DCMAKE_PREFIX_PATH="$package/relocated"
grep '^QuorumKit_DIR:' "$package/consumer/CMakeCache.txt"
cmake --build "$package/consumer"
ctest --test-dir "$package/consumer" --output-on-failure
```

Look at the `QuorumKit_DIR` line. If it points anywhere outside
`relocated`, we've just tested somebody else's SDK. For a shim SDK add
`-DTEST_BRAFT_NODE=ON -DTEST_BRAFT_RPC=ON` and include brpc and protobuf
prefixes in `CMAKE_PREFIX_PATH`.

## Will the Java bridge find the driver?

Use the [Java build](https://github.com/bringhurst/quorumkit/tree/master/api/java#can-the-shop-move-to-another-machine)
to include the bridge in the SDK. It puts `libquorumkit_java` beside
`libquorumkit_native` and the Lean runtime. Copy the matching standalone
JAR to the root of `stage` before packing it. After unpacking, run
`./api/java/test-guide.sh "$package/relocated"` from the same checkout.
The guide runs the sales, restarts and reads with the installed libraries.

## Record the build

Keep the archive, checksum, and inputs together so you can build and
qualify the host with the exact SDK you just tested. If you start with
the `quorumkit-stock-sdk` archive from Linux stock interop CI on
`master`, compare its `inputs.txt` with your build first. Different
headers or system packages? Build and qualify a fresh SDK.
