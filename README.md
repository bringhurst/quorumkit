# QuorumKit

A Raft library with a Lean core, a C ABI, and a C++20 driver.

Here's a lousy way to run an election:

1. Vote for Alice.
2. Tell Alice.
3. Write down “I voted for Alice.”

Pull the plug between 2 and 3. When you come back, Bob would like a word.

QuorumKit puts the write **before** the reply. You can [read the proof](website/docs/explanation/raft-proof-guide.md),
[cut the power](compat/braft/docs/simulation.md), or [elect yourself](website/docs/tutorials/first-replica.md).

## Install with vcpkg

Use the [QuorumKit overlay port](ports/README.md) in your application.

## Build and test

Install [Elan](https://github.com/leanprover/elan), CMake 3.24+, and C and
C++20 compilers. Elan picks up `lean-toolchain`.

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

This rechecks the Lean proofs, audits their axioms, and runs the native tests.

## Library layout

Link `QuorumKit::QuorumKit` and include `quorumkit/driver.hpp`. Give the
[driver](website/docs/reference/library.md) a clock, durable storage, a way
to talk to peers, and a function to apply commands. Run it on one thread.

## Documentation

[Start with the Moon](https://quorumkit.org/docs/) or go straight to the code.

| If you want to… | Start here |
| --- | --- |
| See who does what | [Architecture](website/docs/explanation/architecture-overview.md) |
| Install the library | [Build and test](website/docs/how-to/build-and-test.md) |
| Time a follower catching up | [Benchmarks](benchmarks/README.md) |
| Read the rules | [Lean](lean/), [C ABI](c/include/quorumkit.h), [C++ wrapper](cpp/core/) |
| Plug into an existing system | [C++ driver](cpp/), [compatibility adapters](compat/) |
