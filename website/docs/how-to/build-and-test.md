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
the native library if you move the prefix. The native library exports
only the C entry points listed in `c/abi.txt`.

See [Compatibility adapters](/compat/braft/) for adapter build and test commands.

## Observe a replica

The [observability example](https://github.com/bringhurst/quorumkit/tree/master/examples/observability)
uses the installed C++ driver with spdlog and OpenTelemetry. Its own vcpkg
manifest pins the dependencies. The replica hands off samples of its view
and the reporting thread exports them to local streams. The library has no
telemetry dependencies.
