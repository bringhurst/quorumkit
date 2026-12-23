# Pull the plug twice

A follower writes an entry. It sends “yep.” You cut the power.

Pretty good test. Now move the power cut **one line up**.

| Cut here | What the test has to allow |
| --- | --- |
| During the write | Recovery may find only part of the new suffix. |
| After sync, before the reply | The entry can survive without the leader knowing. |
| After the reply | The leader can count the write even if the follower is down. |

The middle case gets especially entertaining if the follower later
learns the entry committed and takes a snapshot. The leader can spend
the rest of its life asking for an entry the follower just threw away.
[Replay that bug](/compat/braft/simulation) with `--snapshot`.

`./test.sh` rechecks the compiled Lean proofs, audits the axioms they
use, and exercises the C ABI and C++ interfaces. Your host still needs
tests for its actual disk format, transport, timers, and apply order.

Give the test a clock you can advance and a seeded queue of events.
When something awful happens at 3:04:05, you can have 3:04:05 again.
