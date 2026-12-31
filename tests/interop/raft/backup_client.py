"""Recover the saved result of payment 41 after payment 42."""

import sys
from collections.abc import Callable
from dataclasses import dataclass, field
from pathlib import Path

from quorumkit import raft


@dataclass(frozen=True)
class Receipt:
    fee: int
    total: int


@dataclass
class Book:
    total: int = 0
    paid: dict[int, Receipt] = field(default_factory=dict)

    def charge(self, request: int, fee: int) -> int:
        prior = self.paid.get(request)
        if prior is not None:
            return prior.total if prior.fee == fee else -1

        self.total += fee
        self.paid[request] = Receipt(fee, self.total)
        return self.total

    def encode(self) -> bytes:
        return bytes([len(self.paid)]) + b"".join(
            bytes([key, entry.fee, entry.total])
            for key, entry in self.paid.items()
        )

    @classmethod
    def decode(cls, data: bytes) -> "Book":
        assert data and len(data) == 1 + 3 * data[0]
        book = cls()
        for offset in range(1, len(data), 3):
            request, fee, result = data[offset : offset + 3]
            assert request not in book.paid
            assert book.charge(request, fee) == result
        return book


ORIGINAL = bytes([2, 41, 7, 7, 42, 2, 9])


def seed(root: Path) -> None:
    options = raft.SeedOptions(
        workspace=root / "restore",
        owner="alice",
        generation=5,
        decision=(root / "ticket").read_bytes(),
        group="fees-east",
        local="a",
        snapshot_format="receipts/1",
        workspace_bytes=256 << 20,
        reserve_bytes=1 << 20,
    )
    cut = raft.restore_seed(
        options,
        raft.SeedMode.CREATE,
        lambda _, data: (
            data == ORIGINAL and Book.decode(data).charge(42, 2) == 9
        ),
    )
    old, new = cut.source, cut.target
    print(
        old.group,
        old.position.term,
        old.position.index,
        new.group,
        new.position.term,
        new.position.index,
    )


def learn(local: str, disk: str, keys: str, running: str) -> None:
    saved: list[Book] = []

    def prepare(image: raft.Entry) -> Callable[[], None]:
        assert not saved and image.position.index == 1
        candidate = Book.decode(image.data)
        return lambda: saved.append(candidate)

    def unexpected(_: raft.Entry) -> None:
        raise AssertionError("Clients are still closed")

    with raft.Peer(
        "fees-east",
        local,
        disk,
        join_as_learner=True,
        apply=unexpected,
        prepare_restore=prepare,
        snapshot_format="receipts/1",
    ) as voter:
        voter.connect(keys, timeout_ms=9000)
        while voter.status.applied < 6:
            voter.step()
        (book,) = saved
        assert book.encode() == ORIGINAL
        print("Ready", book.charge(42, 2), flush=True)
        while Path(running).exists():
            voter.step(50)


def write(root: Path) -> None:
    now = 0
    book = Book()

    def apply(entry: raft.Entry) -> None:
        request, fee = entry.data
        book.charge(request, fee)

    def prepare(image: raft.Entry) -> Callable[[], None]:
        candidate = Book.decode(image.data)

        def activate() -> None:
            nonlocal book
            book = candidate

        return activate

    with raft.Backup(
        root / "queue",
        instance="registry-2026",
        job="morning",
        group="fees",
        snapshot_format="receipts/1",
        minimum_index=3,
        queue_bytes=256 << 20,
        reserve_bytes=64 << 20,
    ) as job:
        with raft.Peer(
            "fees",
            "a",
            root / "voter",
            bootstrap=["a"],
            clock_ms=lambda: now,
            apply=apply,
            prepare_restore=prepare,
            snapshot_format="receipts/1",
        ) as voter:
            now = voter.status.deadline_ms
            voter.tick()
            term = voter.status.term
            voter.propose(term, bytes([41, 7]))
            last = voter.propose(term, bytes([42, 2]))
            voter.snapshot(book.encode())
            assert job.pin(voter) == last
        job.finish()


if __name__ == "__main__":
    if sys.argv[1] == "seed":
        seed(Path(sys.argv[2]))
    elif sys.argv[1] == "learn":
        learn(*sys.argv[2:])
    elif sys.argv[1] == "write":
        write(Path(sys.argv[2]))
    else:
        assert sys.argv[1] == "read"
        saved = Book.decode(sys.stdin.buffer.read(8))
        print(saved.charge(41, 7), saved.charge(41, 1), saved.charge(43, 1))
