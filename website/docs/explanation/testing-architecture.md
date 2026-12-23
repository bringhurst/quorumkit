---
sidebar_label: Test a crash
---

# Pull the plug twice

A follower writes an entry. It sends “yep.” You cut the power.

Pretty good test. Now move the power cut **one line up**.

| Cut here | What the test has to allow |
| --- | --- |
| During the write | Recovery may find only part of the new suffix. |
| After sync, before the reply | The entry can survive without the leader knowing. |
| After the reply | The leader can count the write even if the follower is down. |

What happens when the follower survives and **only the reply** dies?
Let the follower learn the entry committed and take a snapshot. The
leader can spend the rest of its life asking for an entry the follower
just threw away.
[Replay that bug](/compat/braft/simulation) with `--snapshot`.

`./test.sh` rechecks the compiled Lean proofs, audits the axioms they
use, and exercises the C ABI and C++ interfaces. Your host still needs
tests for its actual disk format, transport, timers, and apply order.

Give the test a clock you can advance and a seeded queue of events.
When something awful happens at 3:04:05, you can have 3:04:05 again.

## Before shipping

- [Measure a slow follower](https://github.com/bringhurst/quorumkit/tree/master/benchmarks) without waiting for a real network.
- [Sample the running replica](https://github.com/bringhurst/quorumkit/tree/master/examples/observability) without stalling it.
- [Unpack the SDK](../how-to/package.md) where the build tree can't help it.
