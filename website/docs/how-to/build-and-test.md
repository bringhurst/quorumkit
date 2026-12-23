# Build and test

How do you run a proof? Around here, `ctest`.

Install [Elan](https://github.com/leanprover/elan), CMake 3.24+, and
C and C++20 compilers. Elan reads the Lean version from `lean-toolchain`.
From the repository root:

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

`./test.sh` runs the proof audit and native smoke tests directly. The
audit asks what the proofs took on faith. The entire guest list is
`propext`, `Classical.choice`, and `Quot.sound`.

CI runs on Ubuntu. On macOS, run `./test.sh` locally and
[test the installed SDK](./package.md) from a fresh directory.
For timing changes, [check the benchmark history](../benchmarks.mdx)
first, then measure both revisions on your own machine.

Each CMake build directory gets its own Lean artifacts. Two builds can
run at once. Point a host build at a different checkout and it gets a
separate Lean workspace too.

## Run with sanitizers

Install Clang and the protobuf compiler and development libraries.

```sh
./test-sanitizers.sh
./test-thread-sanitizer.sh
```

The first runs the native tests and adapter simulations with ASan and
UBSan. Choose compilers with `CC` and `CXX`. Pass a fresh build directory
as the first argument when changing flags. Lake and installed dependencies
build separately. The script lets Lean manage its alternate signal stack
and suppresses LeakSanitizer reports from Lean's GMP allocator.

The second runs the native C and C++ code under TSan in a separate build.
Use a Clang with TSan. On Linux, build the pinned Lean release with
`-DUSE_MIMALLOC=OFF` as CI does. TSan can then see memory reuse through
the system allocator.

## Install the library

On Linux or macOS:

```sh
cmake --install build --prefix "$HOME/.local/quorumkit"
```

Point `CMAKE_PREFIX_PATH` at that directory. In your project:

```cmake
find_package(QuorumKit CONFIG REQUIRED)
target_link_libraries(my_app PRIVATE QuorumKit::QuorumKit)
```

Use `QuorumKit::Core` for the C++ transition wrapper or `QuorumKit::C`
for the C ABI. ABI major 1 exports the names in `c/abi.txt`. Incompatible
changes need a new major. Rebuild C++ clients with new headers or archives.

The Lean runtime and licenses travel with the SDK. Keep the runtime
beside the native library. Your users can leave Elan and Lake at home.

## Package an installed SDK

[Move the SDK and test it](./package.md). For the adapter, see the
[braft build](/compat/braft/).

## Observe a replica

The [observability example](https://github.com/bringhurst/quorumkit/tree/master/examples/observability)
passes snapshots of `ReplicaView` to a reporting thread. Only the example
needs spdlog and OpenTelemetry.
