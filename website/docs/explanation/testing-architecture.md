---
sidebar_label: Test a crash
---

# Pull the plug twice

Suppose B writes Ada's order, sends “yep” to A, and loses power.
When you restart B, there's Steve on the disk. Pretty good test.

Now move the power cut **one line up**. Steve is still there, only
this time A never got the reply. Should the test pass? It depends on
which of B's promises you're checking.

| Cut here | What the test has to allow |
| --- | --- |
| During the write | Recovery may find only part of the new suffix. |
| After sync, before the reply | The entry can survive without the leader knowing. |
| After the reply | The leader can count the write even if the follower is down. |

The middle row is especially entertaining. Let B survive and lose
**only the reply**. A commits Steve with C's help. B learns the order
committed, takes a snapshot, and throws away the old log. Now unplug C.
A needs B again, and the last place A remembers seeing B is an entry
B just threw away.

A leader that always backs up after a rejection can spend the rest of
its life asking for that entry. [Replay the failure](/compat/braft/simulation)
with `--snapshot` and watch the leader find its way forward.

Getting that particular sequence by pulling cables takes patience.
Give the test a clock you can advance and a seeded queue of events.
When something awful happens at 3:04:05, you can have 3:04:05 again.

Use that control to test your host's actual disk format, transport,
timers, and apply order. `./test.sh` covers the library side of the
bargain: it rechecks the compiled Lean proofs, audits their axioms, and
exercises the C ABI and C++ interfaces.

## Before shipping

Once B can catch up every time, ask how long A has to wait for it.
There's a useful check at each stage of the release:

- [Check follower catch-up times](../benchmarks.mdx) against earlier commits.
- [Sample the running replica](https://github.com/bringhurst/quorumkit/tree/master/examples/observability) without stalling it.
- [Unpack the SDK](../how-to/package.md) where the build tree can't help it.
