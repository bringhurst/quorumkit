# Contributing to QuorumKit

Start with a question someone else can check. Can a reader see two values
at one log position? Can a crash erase a write after the server tells
the client it succeeded?
Give the smallest example that answers the question. Use synthetic data.
A replay file can contain every byte the test wrote.

For a guide, pick a case from the [National Goose Registry](https://github.com/bringhurst/quorumkit/blob/master/website/README.md#the-national-goose-registry).
Give the reader a decision to make. If B has just voted for A, try
cutting the power before B sends its reply. What will B tell C after
it restarts?

Show the commands a reader can run in a fresh shell. Name the tools,
inputs and working directory. Show how to start and stop each process.
Explain where a program gets its clock, network and storage. Keep the
operation under study in the example. Run the commands and check the
output before you send the patch.

[Build and test](./build-and-test.md) lists
the tools and commands. Run `./test.sh` from the repository root to check
the Lean proofs, imports, axioms, C ABI and C++ driver.

For [Python changes](./build-and-test.md#check-the-python-code), use a
dataclass for a record and a dictionary for a lookup. Keep annotations
short. Split a function when its type gets hard to read. Use pytest and
fix warnings at the source.

## Name the guarantee

Use [standard terms](../storage/terms.md) in APIs, proofs and traces.
Say what each counter measures and when it resets. For example, an
append acknowledgment from a replica covers a prefix of one log. A
consumer checkpoint tells a reader where to resume. Give each its own
field. Keep product names and configuration keys in the adapter that
reads them.

## Send a patch

Give each commit one job. Keep it buildable. Put the regression test in
the commit that fixes the bug. Send code moves and performance changes as
separate commits. Leave a blank line between groups of related statements.

Name the change in the subject. Use the body to explain the failure and
why the fix works. Include a short replay command for a timing bug. See
[crash tests and simulation](../explanation/testing-architecture.md)
for what to record.

Every Lean proof must pass the import and axiom checks. This includes tests
and examples. Keep each proof complete. Add no axioms or placeholders.

## What makes a change ready?

Use the checklist for the work you are sending. A short counterexample or
a proof can stand on its own.

### Experiment

- [ ] State the question, baseline, workload and fault model.
- [ ] Give one command to repeat the result. Save the initial state and event
      order for a replay. Report search limits and any cutoffs.
- [ ] Show how to spot a wrong answer. Keep a small failing case when one
      turns up. Report progress and cost separately from safety.
- [ ] Keep experimental choices out of the installed runtime.

### Specification, proof or checker

- [ ] State what the caller observes and what the host must guarantee.
      See [what each storage check establishes](../storage/evidence.md).
- [ ] Name the model and the steps the proof covers. Explain how the inputs
      map to real values and what still needs checking in the host.
- [ ] Keep the checker independent of the algorithm. Prove what its answer
      means. Try a valid run, a violation and a trace with a missing record.
- [ ] Include a small example that another project can run on its own data.

### Production library

- [ ] Link the guarantee to the proof and its assumptions. Test the compiled
      implementation against an independent reference.
- [ ] Document who owns each buffer, which thread runs each callback and
      what happens on timeout, cancellation and shutdown.
- [ ] Test failures at the points where data reaches disk or a reply leaves
      the process. Check recovery and replay. Run the relevant sanitizer jobs.
- [ ] For braft changes, check packets, disk files and recovery in both
      directions with stock braft.
- [ ] For a hot path, report the workload and measurements before and after
      the change.
- [ ] Run the same behavior tests through the C, C++, Java, Python and Rust
      APIs. Cover success, errors and cleanup in each language.
- [ ] Test mixed-language peers and handoffs for shared packet and disk formats.
- [ ] Add a runnable example to each [language guide](../api/index.md).
      Show one failure and what the caller can do next.
- [ ] [Install the SDK](./package.md) in a clean
      directory. Build and run the examples outside the source tree.
