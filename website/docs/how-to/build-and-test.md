# Build and test

Install [Elan](https://github.com/leanprover/elan), CMake 3.24 or newer, and
native C and C++20 compilers. Elan uses the Lean version in `lean-toolchain`.

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

Each CMake build directory has its own Lean artifacts. You can build in
separate directories at the same time. If a host points its build at a
second checkout, CMake uses a separate Lean workspace for that checkout.

Use `./test.sh` to run the proof audit and native smoke tests directly.
The audit allows `propext`, `Classical.choice`, and `Quot.sound`.

## Run with sanitizers

Install Clang and the protobuf compiler and development libraries. Run:

```sh
./test-sanitizers.sh
```

The script enables AddressSanitizer and UndefinedBehaviorSanitizer for the
CMake C and C++ builds. It runs the native tests and the adapter simulations.
Use a new build directory when changing compilers or flags. Pass its path
as the first argument. `CC` and `CXX` select the compiler.

The Linux CI job uses this script. Lake and installed dependencies use
their own builds. The job does not instrument the installed Lean runtime.
The script lets Lean manage its alternate signal stack and suppresses
LeakSanitizer reports from Lean's GMP allocator.

Run `./test-thread-sanitizer.sh` with a Clang that includes ThreadSanitizer.
It instruments the native C and C++ tests and libraries in a separate
build directory. On Linux, use a Lean toolchain built with
`-DUSE_MIMALLOC=OFF`. ThreadSanitizer can follow memory reuse through the
system allocator. The Linux CI job builds this toolchain from the pinned
Lean release.

## Install the library

On Linux or macOS, install the built library to a prefix:

```sh
cmake --install build --prefix "$HOME/.local/quorumkit"
```

Point your application's `CMAKE_PREFIX_PATH` at that prefix and use
`find_package(QuorumKit CONFIG REQUIRED)`. Link `QuorumKit::QuorumKit`
for the driver, `QuorumKit::Core` for the C++ transition wrapper, or
`QuorumKit::C` for the C ABI.

The prefix includes the Lean runtime and its licenses. The installed
library does not need Elan or Lake at runtime. Keep the runtime beside
the native library if you move the prefix. The native library has C ABI
major version 1. It exports only the C entry points listed in `c/abi.txt`.
An incompatible C ABI change needs a new major version. Rebuild C++
consumers when updating their QuorumKit headers or archives.

See [Compatibility adapters](/compat/braft/) for adapter build and test commands.

## Package an installed SDK

Build from a clean checkout. Record the commit, tree, target platform,
compiler, and dependency versions used for the build. The shim shares
its brpc and protobuf dependencies with the host. Use the same versions
when building the host that links it.

Stage the prefix and record the archive checksum:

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

After copying the archive and checksum, check the archive before
extracting it:

```sh
(
  set -e
  cd "$package"
  cmake -E sha256sum quorumkit-sdk.tar.gz > archive.sha256
  cmp quorumkit-sdk.tar.gz.sha256 archive.sha256
  rm archive.sha256
  mkdir relocated
  tar -xzf quorumkit-sdk.tar.gz -C relocated
)
```

Build a consumer from the extracted prefix. Use a new build directory
so CMake cannot reuse a QuorumKit package from the original prefix.

```sh
cmake -S tests/install -B "$package/consumer" \
  -DCMAKE_PREFIX_PATH="$package/relocated"
cmake --build "$package/consumer"
ctest --test-dir "$package/consumer" --output-on-failure
```

For a shim SDK, add `-DTEST_BRAFT_NODE=ON -DTEST_BRAFT_RPC=ON` and
include the brpc and protobuf dependency prefixes in `CMAKE_PREFIX_PATH`.
Check that `QuorumKit_DIR` in `CMakeCache.txt` points inside `relocated`.
Keep the archive, checksum, and build inputs together. Use that same
archive when building and qualifying the host.

The Linux stock interop workflow publishes a `quorumkit-stock-sdk`
artifact on master. Its archive uses the braft headers and system
packages listed in `inputs.txt`. Use a matching host build for that
archive. Build and qualify a new SDK when the host uses other inputs.

## Observe a replica

The [observability example](https://github.com/bringhurst/quorumkit/tree/master/examples/observability)
uses the installed C++ driver with spdlog and OpenTelemetry. Its own vcpkg
manifest pins the dependencies. The replica hands off samples of its view
and the reporting thread exports them to local streams. The library has no
telemetry dependencies.
