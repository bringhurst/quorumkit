---
sidebar_label: Package the SDK
---

# Does the SDK work on somebody else's computer?

The north office can correct Dave's file on the machine that built the
SDK. The south office gets a copy in the post. Did we pack everything
Bob needs to run the same program?

Try Bob's end of the handoff before shipping a release. We'll move the
archive away from the build tree and build a client using only what we
unpack.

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

[Compare two readings](../storage/readings.md) with the installed command
or any of the five SDKs. Try a compacted log with its prefix missing.

For BPCon, point `OPENSSL_ROOT_DIR` at the same OpenSSL installation
for the SDK and the client. One check turns off the provider and expects
the verifier to stop. If the process loads two copies of `libcrypto`,
changing the provider in one copy can leave the other running.

With `QUORUMKIT_BUILD_RAFT_PEER=ON` and [TLS](./build-and-test.md#connect-two-peers-over-tls) enabled,
`installed_peer_c` and `installed_peer_cpp` each start three processes.
Install [uv](https://docs.astral.sh/uv/getting-started/installation/) and Cargo.
Run the same example with a wheel and a crate against the moved libraries:

```sh
./api/python/test.sh "$package/relocated/lib"
./api/rust/test.sh "$package/relocated/lib"
```

## Will the Java bridge find the driver?

The [Java build](../java/correction.md#getting-started) puts
`libquorumkit_java` beside `libquorumkit_native` and the Lean runtime.
Build the rest of that SDK. Copy the library and the Registry examples
into it. From the checkout root:

```sh
cd api/java
./gradlew build
kit=$(mktemp -d)
cmake --build build/native --parallel 4
cmake --install build/native --prefix "$kit/stage"
cp build/libs/quorumkit-all.jar build/libs/quorumkit-examples.jar "$kit/stage/"
mv "$kit/stage" "$kit/sdk"

./test-guide.sh "$kit/sdk"
```

For a [group of JVMs](../java/correction.md#three-voters-in-separate-processes),
add `-Ptransport=true` to `./gradlew build` above. That puts
`libquorumkit_transport` in the SDK and runs the three-voter example
in `test-guide.sh`. Add `-Pswim=true` to try [the printer probe](../java/probe.md)
with the moved SDK. Each option works on its own.

The guide runs the corrections, restarts and reads with the moved libraries.
`quorumkit-examples.jar` holds the Registry code and public test keys for the
drawing. Leave that JAR out of your service. Ship `quorumkit-all.jar` and
the native libraries for the target platform.

Still in `api/java`, save the [one-voter program](../java/correction.md#one-voter-on-one-machine)
as `Correction.java`. Can Bob get the old name back with just the
library JAR and the moved SDK?

```sh
java --enable-native-access=ALL-UNNAMED -Djava.library.path="$kit/sdk/lib" \
  -cp "$kit/sdk/quorumkit-all.jar" Correction.java
```

Look for `Before: Dave` and `After: Steve`. The example starts with a
fresh in-memory voter each time. Remove `Correction.java` when you're done.

## Record the build

Keep the archive, checksum, and inputs together so you can build and
qualify the host with the exact SDK you just tested. If you start with
the `quorumkit-stock-sdk` archive from Linux stock interop CI on
`master`, compare its `inputs.txt` with your build first. Different
headers or system packages? Build and qualify a fresh SDK.
