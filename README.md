# QuorumKit

A Raft library with a Lean core, a C ABI, a C++20 driver and a [Java 25 client](java/).

Suppose you've promised a customer that the Moon is now called Steve.
You'd like that promise to survive the loss of a computer. So you run
three copies of your shop and have them elect a leader to take orders.

Call the computers A, B, and C. Here's a lousy way for B to handle the
election:

1. Vote for A.
2. Tell A.
3. Write down “I voted for A.”

Pull the plug between 2 and 3. When B comes back, C would like a word.
With no record of its first vote, B can give both candidates a majority
in the same term. Now two shops can sell the same Moon.

QuorumKit puts the write **before** the reply. You can [follow that vote](website/docs/explanation/architecture-overview.md),
[read the proof](website/docs/explanation/raft-proof-guide.md), or
[cut the power](compat/braft/docs/simulation.md) yourself.

## Install with vcpkg

If your application already uses vcpkg, add the [QuorumKit overlay port](ports/README.md).
To try the shop from this checkout, build the SDK below.

## Build and test

Install [Elan](https://github.com/leanprover/elan), CMake 3.24+, and C and
C++20 compilers. Elan picks up `lean-toolchain`.

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

This rechecks the Lean proofs, audits their axioms, and runs the native tests.
Once they pass, [install the SDK](website/docs/how-to/build-and-test.md#install-the-library)
and [run the shop with one voter](website/docs/tutorials/first-replica.md).
You'll get an election and an order in fewer than 40 lines of C++.

## Library layout

The shop links `QuorumKit::QuorumKit` and includes `quorumkit/driver.hpp`.
To run it on three computers, give each [driver](website/docs/reference/library.md)
a clock, durable storage, a way to talk to peers, and a function to apply
commands. Run each driver on one thread.

## Documentation

[Start with the Moon](https://quorumkit.org/docs/) or go straight to the code.

| If you want to… | Start here |
| --- | --- |
| See who does what | [Architecture](website/docs/explanation/architecture-overview.md) |
| Install the library | [Build and test](website/docs/how-to/build-and-test.md) |
| Run the shop from Java | [Take an order](website/docs/java/first-order.md), [crash the leader](website/docs/java/lost-leader.md), [reopen a store](website/docs/java/restart.md) |
| Coordinate workers | [Check two paths together](website/docs/java/cover.md), [hand over the printer](website/docs/java/printer.md) |
| Time a follower catching up | [Benchmarks](benchmarks/README.md) |
| Read the rules | [Lean](lean/), [C ABI](c/include/quorumkit/raft.h), [C++ wrapper](cpp/core/) |
| Plug into an existing system | [C++ driver](cpp/), [compatibility adapters](compat/) |
