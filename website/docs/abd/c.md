---
sidebar_label: 'C: Save before replying'
---

# Keep the names in C

Who's next for inspection? The [noticeboard](./index.md) at B still
says Gale. C has a later notice for Steve. Bob keeps the names in a C
table with one row for each door. He passes just the version tag and
peer number of each reply to Lean.

Two replies came in. The table has three rows. Which row should he copy?

```sh
cmake -S tests -B build/register
cmake --build build/register --target abd_c
ctest --test-dir build/register -R '^abd_c$' --output-on-failure
```

[ReadSign][c-example] links `QuorumKit::AbdC`. It asks B and C for the
name. Follow `quorumkit_abd_select` in [the header][c-api]. A result of
`QUORUMKIT_ABD_INCOMPLETE` means Bob still needs replies. On success,
`source` names C, peer 2, even though C sent the second of two replies.
The [lookup proof][lookup] checks that Bob can copy just that row.

The host owns the table. It gives each call a fresh sequence number,
checks the sender and keeps the initial value and writer policy fixed.
Reserve counters and sequence numbers on disk before sending. The last
usable number is `INT64_MAX`. Stop on exhaustion or conflicting bytes
for one tag. Only count a reply after its server has saved the pair
or a newer one.

<span id="can-a-one-door-shop-reply-right-away" />

## Can a one-door register reply right away?

Pull the plug just as A saves Steve. Does the next read find Gale
or Steve? Run both cuts through the [C register][c-register].

```sh
cmake --build build/register --target abd_peer
ctest --test-dir build/register -R '^abd_peer$' --output-on-failure
```

Look at `Cut` in [the caller][c-peer]. The [Lean peer][peer] finishes
this write in one step. `quorumkit_abd_begin_write` gives the host a
new [disk image][record]. The receipt stays inside the handle.

Save each nonzero generation on stable storage, then call
`quorumkit_abd_release` once to get the packets and any answer. A
zero generation skips the save. Authenticate each sender before
`quorumkit_abd_receive`. Keep the handle on the thread that opened it.

If a save fails, close the handle. Reopen from the latest complete
image. In `Cut(false)` the disk still says Gale. In `Cut(true)` it says
Steve. Neither caller took home a receipt. Follow [the proof][lookup]
from `start_image` to `deliver_image` to see which bytes the host gets.

<span id="can-bo-finish-an-interrupted-write-in-c" />

## Can Bob finish an interrupted write in C?

With B and C off, Alice has 100 milliseconds to post Steve at A.
What will Bob read if A loses power before Alice gets a receipt?

```sh
cmake --build build/register --target abd_simulation
ctest --test-dir build/register -R '^abd_simulation$' --output-on-failure
```

Follow `InterruptedWrite` in [the C simulation](https://github.com/bringhurst/quorumkit/blob/master/tests/c/abd/simulation.c).
`quorumkit_abd_sim_begin_write` returns a call number. Pass it to
`quorumkit_abd_sim_wait`. The clock advances as packets arrive. Each
trip takes 1 to 14 virtual milliseconds in each direction. With two
peers down, Alice gets `QUORUMKIT_ABD_INCOMPLETE`. She can wait again
on the same call. Starting another write would get `QUORUMKIT_ABD_BUSY`.

Crash A. The call number dies with it. Bring A and B back on their
original disks. Bob reads Steve and paints B. Now switch off A and
bring C back. Which name does Carol find through B and C?

Link `QuorumKit::AbdSimulation` for [these calls](https://github.com/bringhurst/quorumkit/blob/master/api/c/include/quorumkit/abd/simulation.h).
Every door runs the same [Lean peer][peer]. The simulator owns the
clock, packet delays and in-memory disks. It retries the waiting
request once when the network empties. A crash leaves packets in
flight. The simulator drops packets to offline peers and any packet
that would put more than 64 MiB on the wire. Close the simulation to
discard the disks. Use the same seed and calls to repeat the run.

[Try the same crash in C++](./cpp.md) and choose which packets to deliver.

[c-example]: https://github.com/bringhurst/quorumkit/blob/master/tests/c/abd/sign.c
[c-api]: https://github.com/bringhurst/quorumkit/blob/master/api/c/include/quorumkit/abd.h
[c-register]: https://github.com/bringhurst/quorumkit/blob/master/api/c/include/quorumkit/abd/register.h
[c-peer]: https://github.com/bringhurst/quorumkit/blob/master/tests/c/abd/peer.c
[record]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ABD/Records.lean
[lookup]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ABD/History/Native.lean
[peer]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/ABD/Replica.lean
