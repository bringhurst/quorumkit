# Witness

A broker has two slots. During a test it serves streams 41, 42 and 43.
All three have closed by the time the test ends. Did the broker ever
need a third slot?

Witness records what happened and points to the first event that broke a
rule. The [stream example](examples/stream_limit.cpp) checks the same six
events twice. Try to predict both answers.

## Run the example

Use a C++20 compiler and CMake 3.21 or newer. Run these commands from the
QuorumKit root. Witness is a standalone set of headers.

```sh
cmake -S witness -B build/witness
cmake --build build/witness
ctest --test-dir build/witness --output-on-failure
./build/witness/stream_limit
```

```text
Two slots: limit exceeded at event 3
Three slots: passed all 6 events
```

Move the release of stream 41 ahead of the admission of stream 43.
Draw the active set after each event. Which prediction in the example
needs to change?

## What we want to do

Give a test, a simulator and a proof checker the same account of a run.
The application records facts at the point where it knows them. The
caller chooses the rules and can add another check after the run.

Start small. Give one test a rule that catches a bug you know how to
trigger. Run it across the schedules your simulator already explores.
Keep the seed and the first failing event so someone else can repeat it.

The current checks run in C++. We want to prove a checker sound in Lean
and call the compiled rule through C. For the broker, the proof would
show that the number of active streams stayed within the limit at every
step of an accepted history. The application would keep the same calls
to `Emit`.

## Record once

Give the broker a [sink](include/witness/sink.hpp). Record an admission
when the broker grants a slot. Record a release when the slot becomes
available again. Use the stream ID. Several streams can share a connection.

```cpp
#include <witness/contracts/capacity.hpp>
#include <witness/session.hpp>

using Stream = witness::ResourceEvent<int>;

void Serve(witness::Sink<Stream> sink) {
  sink.Emit(Stream::Acquire(41));
  sink.Emit(Stream::Acquire(42));
  sink.Emit(Stream::Acquire(43));

  sink.Emit(Stream::Release(41));
  sink.Emit(Stream::Release(42));
  sink.Emit(Stream::Release(43));
}
```

A default sink ignores events. Call `sink.Enabled()` before doing expensive
work to build an event. A sink borrows its recorder. Keep the recorder
alive until the last call to `Emit` returns.

## Check the run

Create one [session](include/witness/session.hpp) per test. In a simulator,
let the test runner own the session so the history survives a broker crash.
Record any slots freed by the crash. Use one thread and send each event in
the order the simulator runs it.

```cpp
witness::Session<Stream> run;
Serve(run.GetSink());

const auto two = run.Check(witness::Capacity<int>{2});
const auto three = run.Check(witness::Capacity<int>{3});
```

`Check` starts at event 1 with its own copy of the rule. `through` counts
the events checked. In GoogleTest, `EXPECT_TRUE(three.Passed())` checks
that the run passed with three slots.

| Status | What happened |
| --- | --- |
| `kViolation` | Event `through` broke the rule. |
| `kIncomplete` | Recording stopped after `through` events. |
| `kEmpty` | The session saw no events. Check the wiring and the workload. |
| `kPassed` | The rule accepted every recorded event. |

The session copies events into memory. Use values that own their data.
Call `run.MarkGap()` as soon as you miss an event. A failed copy also
marks a gap. Recording stops there. `Check` reports any earlier violation.
Only `kPassed` makes `Passed()` true.

A pass covers the events the application reported. Witness relies on the
caller to observe every relevant change and report gaps. Sampling can hide
an admission. Pick a run and record every admission and release in it.

## Pick a rule

- [Capacity](include/witness/contracts/capacity.hpp) starts with one empty
  pool. It counts distinct active IDs. A repeated admission counts once.
  Releasing an inactive ID has no effect.
- [Monotonic](include/witness/contracts/monotonic.hpp) follows one integer
  counter. A repeated reading passes. A drop or a wrap to zero fails.

To check an application rule, give it a `bool Observe(const Event&)`
method. Keep any state the next step needs in the rule. Return `false`
when the current event breaks the rule. Pass a fresh rule to `run.Check`.

## Use Witness in another project

Install the headers and the CMake target:

```sh
cmake --install build/witness --prefix "$HOME/.local"
```

Add these lines after you create your simulator target. Point
`CMAKE_PREFIX_PATH` at the install prefix when you configure the build.

```cmake
find_package(Witness CONFIG REQUIRED)
target_link_libraries(simulator PRIVATE Witness::Api)
```

You can also use `add_subdirectory(path/to/quorumkit/witness witness)`
and link the same target.
