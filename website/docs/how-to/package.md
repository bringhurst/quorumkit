# Does the SDK work on somebody else's computer?

A library can pass every test on your machine thanks to a file you
forgot to ship. Let's be somebody else for a minute.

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

Copy the archive and checksum to a clean directory. Set `package` to
that directory if it changed. Check the bytes before unpacking:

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

Check that `QuorumKit_DIR` points inside `relocated`. For a shim SDK add
`-DTEST_BRAFT_NODE=ON -DTEST_BRAFT_RPC=ON` and include brpc and protobuf
prefixes in `CMAKE_PREFIX_PATH`.

Keep the archive, checksum, and inputs together. Build and qualify the
host with that archive. Linux stock interop CI publishes `quorumkit-stock-sdk`
on `master`. Compare its `inputs.txt` with your build first. Different
headers or system packages? Build and qualify a fresh SDK.
