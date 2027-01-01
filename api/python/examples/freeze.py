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
