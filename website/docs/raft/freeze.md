---
sidebar_label: Reserve a snapshot slot
description: Check space before encoding the fee book. Refuse a late save and recover Bob's original reply after compaction.
---

# Can Alice still publish the copy of 7?

A keeps the National Goose Registry's fee book. Bob pays 7 and loses
his reply. Alice freezes the book at index 2. Before she can save it,
A applies another fee of 2 at index 3. The total is now 9.

A snapshot ticket names one applied prefix on one open voter. A refuses
the old ticket. Which bytes must Alice save at index 3 so Bob can retry
his payment after the log starts at 4?

## Try two space readings

From the checkout root on Linux or macOS, use the [native build
tools](../how-to/build-and-test.md), protobuf, zlib, uv and Python 3.11
or later. One process opens the same voter twice. It uses a local disk
and needs no network.

```sh
work=$(mktemp -d)
cmake -S . -B "$work/build" -DQUORUMKIT_BUILD_RAFT_PEER=ON -DCMAKE_BUILD_TYPE=Release
cmake --build "$work/build" --parallel 4
cmake --install "$work/build" --prefix "$work/sdk"
lib=libquorumkit_native.so
if [ "$(uname)" = Darwin ]; then lib=libquorumkit_native.dylib; fi
export QUORUMKIT_NATIVE="$work/sdk/lib/$lib"
uv venv --python '>=3.11' "$work/venv"
uv pip install --python "$work/venv/bin/python" ./api/python
"$work/venv/bin/python" -I -Werror api/python/examples/freeze.py "$work/a"
```

Expect:

```text
low space RESERVE
discard 7 at 2
Bob 2 Carol 3 wanted 3
save 9 at 3 by ENTRIES
retry 1 reply 7
total 9
```

The opening election writes a no-op at index 1. Bob's payment brings
the count to two applied entries. The [entry limit](../reference/storage.md#when-should-the-owner-freeze-the-next-image)
asks for a snapshot. The first reading leaves only 4,096 bytes free.
The pool sets all of it aside for required writes. Alice gets a reason
to wait before she spends any time encoding.

The second reading gives the pool 1 MiB. The writer allows for the
largest joint voter list, both names, the record header, two bytes of
state and a checksum. The file adds a four-byte count. Rounded up to
4,096-byte blocks, the stage needs 66 blocks. With 4,096 bytes of log
growth and the reserve, it fits. These readings are synthetic. A real
host must measure space outside the voter and account for other writers
on the volume.

Bob asks for a copy through index 2. His request joins the first job.
Carol's fee changes the applied prefix before publication. She asks for
index 3. The old ticket returns `None`. Checking Bob's wait again shows
his original target of 2 and a pending minimum of 3 across both requests.

The next ticket covers both fees. A publishes the two bytes `07 09` and compacts through
index 3. Each byte is the saved result of one payment. On restart the
book can check the amount for payment 1 and return 7. The total stays 9.

## Keep the slot with the bytes

Use one pool per process and volume. Choose a job count, total memory
and staging allowances and a reserve. Charge the live application,
frozen copy, encoded state and scratch buffers to the host allowance.
Enforce the declared state limit in the encoder. The native writer
charges two image records. Java also charges three bridge copies.
These are reservations for the declared work. Check actual memory and
space use separately.

| Host | Before encoding | Finish on the voter thread |
| --- | --- | --- |
| C, `<quorumkit/raft/capture.h>` | `quorumkit_raft_peer_reserve_capture` | `quorumkit_raft_peer_publish_capture`, drain effects, then free the buffers and call `quorumkit_raft_capture_ticket_close` |
| C++, `<quorumkit/raft/capture.hpp>` | `SnapshotPool::Reserve` | `Ticket::Publish`, then drop the ticket after the buffers |
| Java | `replica.saveSnapshot(pool, request, timeout)` | The owner returns `Saved`, `Skipped` or `Retry` after a full private stage. |
| Python | `with pool.reserve(peer, request) as job` | `job.publish(state)` inside the block |
| Rust | `pool.reserve(&mut peer, now, request)?` | `job.publish(&mut peer, now, &state)?`, then drop the buffers and ticket |

Freeze on the owner before its next event. Give a worker only a private
copy. Check the complete candidate before publication. The synchronous
writer requires the selected prefix to still be current. A ticket can
publish once. A deadline tie expires it. After a [failed save](./last-update.md#did-the-save-finish),
preserve the store and check the last outcome before reopening.

Use a shared monotone clock for pacing. A rate in bytes per second
needs a burst large enough for a whole stage. A canceled job may have
written the stage, so only elapsed time restores rate credit. In C, set
`has_pool_ms` and `pool_ms` when each voter counts time from its own
open. A pacing alarm uses the pool clock. An age alarm uses the voter
clock. The host arranges the next check.

## Can B finish before A cuts again?

A saves 7 at index 2 and applies another fee of 2 at index 3. B starts
copying the image at 2. If A cuts again at 3, B may have to fetch
another image. A can give B time to finish the first copy and ask for
entry 3.

Set `grace` on the capture request to allow a delay. The default is off.
The [owner][suffix] starts one clock at the first deferral on this base.
All peers share that deadline. A lost reply, a second offer and a fresh
space reading cannot extend it. Only a routine entry or byte trigger can
wait. A manual save, storage pressure and a due age alarm bypass the delay.

| Host | Allow 50 ms and up to 4,096 log bytes | Reason to recheck |
| --- | --- | --- |
| C | `has_grace = true` and `grace = (quorumkit_raft_snapshot_grace){50, 4096}` | `QUORUMKIT_RAFT_CAPTURE_REPLAY` |
| C++ | `SnapshotPool::Grace{50, 4096}` | `SnapshotPool::Reason::kReplay` |
| Java | `Optional.of(new SnapshotPool.Grace(Duration.ofMillis(50), 4096))` | `SnapshotPool.Reason.REPLAY` |
| Python | `raft.SnapshotGrace(50, 4096)` | `raft.SnapshotSkip.REPLAY` |
| Rust | `Some(SnapshotGrace { max_delay: Duration::from_millis(50), max_log_bytes: 4096 })` | `SnapshotSkip::Replay` |

Recheck on new log work, on a follower reply and at the alarm on the
voter clock. The [Java schedule](../java/snapshot-age.md) handles those
checks. The [rule][grace] counts all visible log bytes above the image,
including entries waiting for commit. A missing measurement leaves the
writer free to proceed. Reaching either limit ends the wait. The writer
still needs the usual memory, space and rate credit.

In [the file run][wait], a one-byte command costs 25 log bytes. Keep C
offline and set the allowance to 50 bytes. A and B commit one command.
A saves another and waits for B's acknowledgment. The second command
uses the rest of the allowance. A can now cut through the first command.
The second stays in the log.

The [proof][grace-proof] checks both limits and the earlier age alarm.
A slow link can still fall behind. No delay changes a vote, a learner
deadline or the records a follower can fetch below a published cut.

[suffix]: https://github.com/bringhurst/quorumkit/blob/master/api/cpp/src/raft/peer/capture_lease.cpp
[grace]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/Capture/Grace.lean
[grace-proof]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Snapshot/Grace.lean
[wait]: https://github.com/bringhurst/quorumkit/blob/master/tests/cpp/raft/endpoint.cpp

## What if the stage fills the disk?

A volume reading can go stale before the write. If the reserved writer
gets `ENOSPC` on its private stage and knows that the old name still
holds, the last save reports `UNCHANGED`. Required writes can continue.
Return the slot after releasing the buffers. Check free space again and
reduce new client work before it uses the reserve.

C reports `BUSY`. C++, Python and Rust report `Peer::Busy`, `BusyError`
and `PeerError::Busy`. Reserve again to get `BACKOFF` and the next
check on the voter clock. Java returns `SnapshotPool.Retry` with the
old base and a delay. The first alarm is 250 ms from the start of the
failed publication attempt. Repeated failures above the same base
double the delay up to 30 seconds. The host schedules the check. A
new base starts the sequence over. Keep automatic retries off after a
codec failure or a clock overflow.

The same error on a directory sync after rename can leave either
image on disk. A failed prefix edit can leave the new image ahead of
the log marker. Both stop the owner. [Inspect the stopped store](./voter-recovery.md#inspect-a-stopped-voter)
before reopening. A direct save without a reservation still stops on
any storage failure.

## Can two callers share a save?

Each voter keeps one pending index. [The queue rule][demand] keeps
the greatest requested minimum until the published cut covers it.
A zero minimum selects the applied index when the owner handles the
request. A minimum ahead of application stays with the caller. Ask
again after those entries apply.

| Host | Request a local cut | Check the original target |
| --- | --- | --- |
| C | `quorumkit_raft_peer_request_capture` | `quorumkit_raft_peer_check_capture` |
| C++ | `SnapshotPool::Ask` | `SnapshotPool::Check` |
| Java | `replica.requestSnapshot` | `replica.checkSnapshot` |
| Python | `pool.ask` | `pool.check` |
| Rust | `SnapshotPool::ask` | `wait.check` |

On `READY`, try to reserve through `wanted`. `JOIN` means the current
job can cover the request. `DEFER` means an older worker still owns
the slot. Neither answer guarantees a save. Check after an event or a
worker completion. On `COVERED`, read `base` for the actual position.
Before the first applied entry the base can be empty. A new owner
rejects old waits. Give it the original minimum in a fresh request.

[The proof][queue-proof] assumes the owner reports only completed cuts.
It shows that an empty queue after an accepted request implies coverage
through the original target. Progress still needs space, a working codec
and a writer that can finish on the selected prefix.

[demand]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/Capture/Demand.lean
[queue-proof]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/History/Snapshot/Demand.lean

## Run the book

[The program][book] accepts two numbered payments in order. The total
must fit in a byte. Each fee is positive. The immutable bytes in
`replies` double as the encoded state. The example delays publication
by running one more command on the owner. The virtual clock jumps to
each election deadline and stands still during the two payments.

```python
"""Can the Registry publish 7 after applying a second fee of 2?"""

import argparse
from collections.abc import Callable
from dataclasses import replace

from quorumkit import raft


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("directory")
    args = parser.parse_args()
    now = 0
    replies = b""

    def charge(entry: raft.Entry) -> None:
        nonlocal replies
        number, fee = entry.data
        if not 1 <= number <= 2 or number > len(replies) + 1 or not fee:
            raise ValueError("Expected payment 1 or 2 in order")
        total = replies[0] if number == 2 else 0
        if number <= len(replies):
            if replies[number - 1] != total + fee:
                raise ValueError("Payment changed on retry")
            return
        replies += bytes([total + fee])

    def check(data: bytes) -> bytes:
        if not 1 <= len(data) <= 2 or not 0 < data[0] <= data[-1]:
            raise ValueError("Expected one or two saved results")
        if len(data) == 2 and data[0] == data[1]:
            raise ValueError("Expected a positive second fee")
        return data

    def prepare(image: raft.Entry) -> Callable[[], None]:
        saved = check(image.data)

        def activate() -> None:
            nonlocal replies
            replies = saved

        return activate

    def voter(*, create: bool) -> raft.Peer:
        return raft.Peer(
            "fees",
            "a",
            args.directory,
            bootstrap=["a"] if create else None,
            clock_ms=lambda: now,
            apply=charge,
            prepare_restore=prepare,
            snapshot_format="two-payments/1",
        )

    with (
        raft.SnapshotPool(
            jobs=1,
            memory_bytes=1 << 20,
            staging_bytes=1 << 20,
            reserve_bytes=4096,
        ) as pool,
        voter(create=True) as a,
    ):
        now = a.status.deadline_ms
        a.tick()
        term = a.status.term
        a.propose(term, bytes([1, 7]))
        request = raft.SnapshotRequest(
            policy=raft.SnapshotPolicy(max_log_entries=2),
            check=raft.SnapshotCheck.ROUTINE,
            max_state_bytes=2,
            host_bytes=4096,
            growth_bytes=4096,
            block_bytes=4096,
            deadline_ms=now + 100,
            free_bytes=4096,
        )
        with pool.reserve(a, request) as low:
            if isinstance(low, raft.SnapshotSkipped):
                print(f"low space {low.reason.name}")

        request = replace(request, free_bytes=1 << 20)
        with pool.reserve(a, request) as job:
            if isinstance(job, raft.SnapshotSkipped):
                raise RuntimeError(job.reason)
            frozen = check(replies)
            bob = pool.ask(a).wait
            a.propose(term, bytes([2, 2]))
            carol = pool.ask(a).wait
            if bob is None or carol is None:
                raise RuntimeError("Expected two pending requests")
            if job.publish(frozen) is not None:
                raise RuntimeError("Published stale state")
            print(f"discard {frozen[-1]} at {job.index}")
            del frozen

        wanted = pool.check(a, bob).wanted
        if wanted is None:
            raise RuntimeError("Missing request")
        print(f"Bob {bob.target} Carol {carol.target} wanted {wanted}")
        request = replace(request, minimum=wanted)
        with pool.reserve(a, request) as current:
            if isinstance(current, raft.SnapshotSkipped):
                raise RuntimeError(current.reason)
            cut = current.publish(check(replies))
            if cut is None:
                raise RuntimeError("Capture expired")
            print(
                f"save {replies[-1]} at {cut.index} by {current.trigger.name}"
            )
        for caller in (bob, carol):
            answer = pool.check(a, caller)
            if answer.base != cut or answer.wanted is not None:
                raise RuntimeError("Incomplete snapshot")

    replies = b""
    with voter(create=False) as back:
        now = back.status.deadline_ms
        back.tick()
        back.propose(back.status.term, bytes([1, 7]))
        if not back.check_read(back.begin_read(back.status.term)):
            raise RuntimeError("Wait for a quorum")
        print(f"retry 1 reply {replies[0]}")
        print(f"total {replies[-1]}")


if __name__ == "__main__":
    main()
```

A holds the only vote. Its quorum read can complete locally after the
new election. The drill assumes one writer and a disk that honors syncs.
Keep the identity, hard state, image and log together under
`$work/a/quorumkit`. Both opens close on leaving the `with` block.
Remove the disposable voter and SDK when finished:

```sh
unset QUORUMKIT_NATIVE
rm -rf "$work"
```

[book]: https://github.com/bringhurst/quorumkit/blob/master/api/python/examples/freeze.py
