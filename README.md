# QuorumKit

QuorumKit is a Raft library with a Lean core, a C ABI, and a C++ API.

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
- [`cpp/include/quorumkit.h`](cpp/include/quorumkit.h) defines the C ABI.
- [`cpp/include/quorumkit/`](cpp/include/quorumkit/) contains the C++ API.
- [`compat/`](compat/) contains optional compatibility adapters.

Create, use, and destroy each `Replica` on one thread. A direct caller must
sync a new term, vote, or log edit before acknowledging a request.

## Documentation

- [First replica](website/docs/tutorials/first-replica.md) starts a single-voter election.
- [Build and test](website/docs/how-to/build-and-test.md) lists the tools and commands.
- [Library reference](website/docs/reference/library.md) describes the public interfaces.
- [Architecture](website/docs/explanation/architecture-overview.md) describes the core and host.
