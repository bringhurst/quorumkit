# QuorumKit

QuorumKit is a Raft library with a Lean core, a C ABI, and a C++ API.

## Install with vcpkg

Use the [QuorumKit overlay port](ports/README.md) in your application.

## Build and test

Install [Elan](https://github.com/leanprover/elan), CMake 3.24 or newer, and
native C and C++20 compilers. Elan selects the version in `lean-toolchain`.

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

The tests recheck the compiled Lean declarations, audit their axiom
dependencies, and exercise the C and C++ interfaces.

## Library layout

- [`lean/`](lean/) contains the consensus rules and their proofs.
- [`c/`](c/) wraps Lean and defines the C ABI in [`quorumkit.h`](c/include/quorumkit.h).
- [`cpp/`](cpp/) contains the typed C++ driver and its storage interfaces.
- [`cpp/core/`](cpp/core/) wraps the C ABI for callers of the Lean transitions.
- [`compat/`](compat/) contains optional compatibility adapters.

Link `QuorumKit::QuorumKit` and include `quorumkit/driver.hpp`. The driver
runs elections, replication, voter changes, and ordered apply on one
thread. The host owns storage, transport, and time.

## Documentation

- [First replica](website/docs/tutorials/first-replica.md) starts a single-voter election.
- [Build and test](website/docs/how-to/build-and-test.md) lists the tools and commands.
- [Native benchmarks](benchmarks/README.md) measure commit, follower catch-up, and C to Lean calls.
- [Library reference](website/docs/reference/library.md) describes the public interfaces.
- [Architecture](website/docs/explanation/architecture-overview.md) describes the core and host.
