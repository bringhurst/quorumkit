"""Which fee did the Registry finish applying before the book failed?"""

import argparse
from collections.abc import Callable

from quorumkit import raft


def show(view: raft.Diagnostics) -> None:
    log = view.log
    if log is None or log.snapshot is None or view.last_update is None:
        raise RuntimeError("Missing cut or application position")

    last = view.last_update
    print(
        f"cut {log.snapshot.index} first {log.first_index} driver {log.applied}"
    )
    print(f"last update term {last.term} index {last.index}")


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("action", choices=["save", "stop", "recover"])
    parser.add_argument("directory")
    args = parser.parse_args()
    now = 0
    total = 0

    def charge(entry: raft.Entry) -> None:
        nonlocal total
        (fee,) = entry.data
        if args.action == "stop" and fee == 2:
            raise OSError("Fee book offline")
        total += fee

    def prepare(image: raft.Entry) -> Callable[[], None]:
        (saved,) = image.data

        def activate() -> None:
            nonlocal total
            total = saved
            print(f"restored {total} at {image.position.index}")

        return activate

    with raft.Peer(
        "fees",
        "a",
        args.directory,
        bootstrap=["a"] if args.action == "save" else None,
        snapshot_format="total/1",
        apply=charge,
        prepare_restore=prepare,
        clock_ms=lambda: now,
    ) as peer:
        now = peer.status.deadline_ms
        try:
            peer.tick()
        except raft.ApplicationError as failure:
            if args.action != "stop" or not isinstance(
                failure.__cause__, OSError
            ):
                raise
            print(failure.__cause__)
            show(peer.diagnostics)
            return

        term = peer.status.term
        if args.action == "save":
            peer.propose(term, bytes([7]))
            peer.snapshot(bytes([total]))
            saves = peer.take_snapshot_saves()
            (saved,) = saves.records
            print(f"save {saved.result.name} image bytes {saved.image_bytes}")

            peer.propose(term, bytes([2]))
            peer.propose(term, bytes([1]))

        if not peer.check_read(peer.begin_read(term)):
            raise RuntimeError("Wait for a quorum")
        print(f"total {total}")
        show(peer.diagnostics)


if __name__ == "__main__":
    main()
