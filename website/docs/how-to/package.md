---
sidebar_label: Package the SDK
---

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

With braft and [TLS](./build-and-test.md#connect-two-peers-over-tls) enabled,
`installed_peer_c` and `installed_peer_cpp` each start three processes.
To run the same example with a wheel and a crate, use the moved libraries:

```sh
./api/python/test.sh "$package/relocated/lib"
./api/rust/test.sh "$package/relocated/lib"
```

## Will the Java bridge find the driver?

The [Java build](../java/first-order.md#open-for-business) puts
`libquorumkit_java` beside `libquorumkit_native` and the Lean runtime.
Build the rest of that SDK. Copy the library and the shop examples
into it. From the checkout root:

```sh
cd api/java
./gradlew build
shop=$(mktemp -d)
cmake --build build/native --parallel 4
cmake --install build/native --prefix "$shop/stage"
cp build/libs/quorumkit-all.jar build/libs/quorumkit-examples.jar "$shop/stage/"
mv "$shop/stage" "$shop/sdk"

./test-guide.sh "$shop/sdk"
```

For a [group of JVMs](../java/first-order.md#three-voters-in-separate-processes),
add `-Ptransport=true` to `./gradlew build` above. That puts
`libquorumkit_transport` in the SDK and runs the three-voter example
in `test-guide.sh`. Add `-Pswim=true` to try [the printer probe](../java/probe.md)
with the moved SDK. Each option works on its own.

The guide runs the sales, restarts and reads with the moved libraries.
`quorumkit-examples.jar` holds the shop code and public test keys for the
drawing. Leave that JAR out of your service. Ship `quorumkit-all.jar` and
the native libraries for the target platform.
To try [Moon.java](../java/first-order.md) with this copy, run:

```sh
java --enable-native-access=ALL-UNNAMED -Djava.library.path="$shop/sdk/lib" \
  -cp "$shop/sdk/quorumkit-all.jar" Moon.java
```

## Record the build

Keep the archive, checksum, and inputs together so you can build and
qualify the host with the exact SDK you just tested. If you start with
the `quorumkit-stock-sdk` archive from Linux stock interop CI on
`master`, compare its `inputs.txt` with your build first. Different
headers or system packages? Build and qualify a fresh SDK.
