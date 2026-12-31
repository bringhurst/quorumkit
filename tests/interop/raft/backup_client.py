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
    if sys.argv[1] == "write":
        write(Path(sys.argv[2]))
    else:
        assert sys.argv[1] == "read"
        saved = Book.decode(sys.stdin.buffer.read(8))
        print(saved.charge(41, 7), saved.charge(41, 1), saved.charge(43, 1))
