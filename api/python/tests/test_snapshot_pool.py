"""Can a slow encoder save 7 after the owner applies a fee of 2?"""

import copy
from collections.abc import Generator
from concurrent.futures import ThreadPoolExecutor
from dataclasses import dataclass, replace
from pathlib import Path

import pytest
from test_peer import LIVE

from quorumkit import raft

pytestmark = pytest.mark.skipif(not LIVE, reason="SDK has no live voter")


@dataclass
class Book:
    directory: Path
    now: int = 0
    total: int = 0

    def apply(self, entry: raft.Entry) -> None:
        self.total += int(entry.data)

    def restore(self, image: raft.Entry) -> None:
        self.total = int.from_bytes(image.data, "big")

    def open(self, *, create: bool) -> raft.Peer:
        return raft.Peer(
            self.directory.name,
            "a",
            self.directory,
            bootstrap=["a"] if create else None,
            clock_ms=lambda: self.now,
            apply=self.apply,
            snapshot_format="total/1",
            prepare_restore=lambda image: lambda: self.restore(image),
        )

    def charge(self, voter: raft.Peer) -> raft.LogPosition:
        self.now = voter.status.deadline_ms
        voter.tick()
        return voter.propose(voter.status.term, b"7")

    def request(self) -> raft.SnapshotRequest:
        return raft.SnapshotRequest(
            policy=raft.SnapshotPolicy(max_log_entries=2),
            check=raft.SnapshotCheck.ROUTINE,
            max_state_bytes=2,
            host_bytes=256,
            growth_bytes=4096,
            block_bytes=4096,
            deadline_ms=self.now + 50,
            free_bytes=1 << 20,
        )


def slots(pace: raft.SnapshotRate | None = None) -> raft.SnapshotPool:
    return raft.SnapshotPool(
        jobs=1,
        memory_bytes=1 << 20,
        staging_bytes=1 << 20,
        reserve_bytes=4096,
        pace=pace,
    )


@pytest.fixture
def book(tmp_path: Path) -> Book:
    return Book(tmp_path / "fees")


@pytest.fixture
def pool() -> Generator[raft.SnapshotPool, None, None]:
    with slots() as opened:
        yield opened


def test_frozen_prefix(book: Book, pool: raft.SnapshotPool) -> None:
    with book.open(create=True) as a, ThreadPoolExecutor(1) as worker:
        first = book.charge(a)
        request = book.request()
        with pool.reserve(a, request) as frozen:
            assert isinstance(frozen, raft.SnapshotTicket)
            assert frozen.trigger is raft.SnapshotAction.ENTRIES
            assert frozen.index == first.index
            encoded = worker.submit(int.to_bytes, book.total, 2, "big")
            later = a.propose(a.status.term, b"2")
            assert book.total == 9 and encoded.result() == b"\0\x07"
            with pytest.raises(TypeError):
                copy.copy(frozen)
            with pytest.raises(RuntimeError, match="opening thread"):
                worker.submit(frozen.publish, b"\0\x07").result()
            assert frozen.publish(encoded.result()) is None
            with pytest.raises(RuntimeError, match="spent"):
                frozen.publish(b"\0\x09")
            with pool.reserve(a, request) as busy:
                assert busy == raft.SnapshotSkipped(raft.SnapshotSkip.RUNNING)
            with pytest.raises(raft.BusyError):
                a.snapshot(b"\0\x09")
            del encoded
        assert a.latest_snapshot_save is None
        with pytest.raises(RuntimeError, match="stopped"):
            frozen.publish(b"\0\x09")

        with pool.reserve(a, request) as current:
            assert isinstance(current, raft.SnapshotTicket)
            assert current.publish(book.total.to_bytes(2, "big")) == later
        with pool.reserve(a, replace(request, minimum=first.index)) as old:
            assert old == raft.SnapshotSkipped(
                raft.SnapshotSkip.UNCHANGED, base=later.index
            )
        assert len(a.take_snapshot_saves().records) == 1

    book.total = 0
    with book.open(create=False) as reopened:
        assert book.total == 9 and reopened.diagnostics.last_restore == later


def test_two_waiters(book: Book, pool: raft.SnapshotPool) -> None:
    place = raft.SnapshotPlace
    with book.open(create=True) as a:
        first = book.charge(a)
        assert pool.ask(a, 3) == raft.SnapshotInterest(
            place.BEHIND, None, None, None
        )
        request = book.request()
        with pool.reserve(a, request) as job:
            assert isinstance(job, raft.SnapshotTicket)
            joined = pool.ask(a)
            assert joined.place is place.JOIN and joined.wait is not None
            bob = joined.wait
            assert bob.target == first.index
            later = a.propose(a.status.term, b"2")
            queued = pool.ask(a)
            assert queued.place is place.DEFER and queued.wait is not None
            carol = queued.wait
            assert carol.target == later.index
            assert job.publish(b"\0\x07") is None

        retry = pool.check(a, bob)
        assert retry == raft.SnapshotInterest(
            place.READY, None, later.index, bob
        )
        with pool.reserve(a, replace(request, minimum=later.index)) as current:
            assert isinstance(current, raft.SnapshotTicket)
            assert current.publish(book.total.to_bytes(2, "big")) == later
        for wait in (bob, carol):
            assert pool.check(a, wait) == raft.SnapshotInterest(
                place.COVERED, later, None, None
            )
        with pytest.raises(OverflowError):
            pool.check(a, replace(carol, target=1 << 64))

    with book.open(create=False) as back:
        with pytest.raises(ValueError, match="different voter"):
            pool.check(back, bob)
        assert pool.ask(back, first.index).base == later


def test_abandon(book: Book, pool: raft.SnapshotPool) -> None:
    with book.open(create=True) as a:
        edit = book.charge(a)
        request = book.request()
        for check, reason in (
            (
                replace(request, free_bytes=None),
                raft.SnapshotSkip.UNKNOWN_SPACE,
            ),
            (replace(request, free_bytes=4096), raft.SnapshotSkip.RESERVE),
            (
                replace(request, minimum=edit.index + 1),
                raft.SnapshotSkip.BEHIND,
            ),
        ):
            with pool.reserve(a, check) as skipped:
                assert skipped == raft.SnapshotSkipped(reason)
        with pytest.raises(KeyboardInterrupt), pool.reserve(a, request) as job:
            assert isinstance(job, raft.SnapshotTicket)
            raise KeyboardInterrupt
        with pool.reserve(a, request) as large:
            assert isinstance(large, raft.SnapshotTicket)
            with pytest.raises(ValueError, match="encoder limit"):
                large.publish(b"123")
        with pool.reserve(a, request) as last:
            assert isinstance(last, raft.SnapshotTicket)
            book.now = request.deadline_ms
            assert last.publish(b"\0\x07") is None
        with pool.reserve(a, request) as expired:
            assert expired == raft.SnapshotSkipped(raft.SnapshotSkip.EXPIRED)
        assert a.latest_snapshot_save is None
        assert a.propose(a.status.term, b"2").index == 3 and book.total == 9


def test_interrupted_admission(
    book: Book, pool: raft.SnapshotPool, monkeypatch: pytest.MonkeyPatch
) -> None:
    # Interrupt after C writes the output slot, before Python sees the
    # status. The failed enter must still return the only permit.
    reserve = pool._lib.quorumkit_raft_peer_reserve_capture

    def interrupt(*args: object) -> None:
        assert reserve(*args) == 0
        raise KeyboardInterrupt

    with book.open(create=True) as a:
        book.charge(a)
        with monkeypatch.context() as patch:
            patch.setattr(
                pool._lib, "quorumkit_raft_peer_reserve_capture", interrupt
            )
            with (
                pytest.raises(KeyboardInterrupt),
                pool.reserve(a, book.request()),
            ):
                pytest.fail("The interrupted reservation escaped")
        with pool.reserve(a, book.request()) as retry:
            assert isinstance(retry, raft.SnapshotTicket)


def test_pacing_and_close(book: Book) -> None:
    with (
        slots(raft.SnapshotRate(4096, 300_000)) as pool,
        book.open(create=True) as a,
    ):
        edit = book.charge(a)
        request = replace(book.request(), deadline_ms=book.now + 100_000)
        with pool.reserve(a, request) as canceled:
            assert isinstance(canceled, raft.SnapshotTicket)
        with pool.reserve(a, request) as paced:
            assert isinstance(paced, raft.SnapshotSkipped)
            assert paced.reason is raft.SnapshotSkip.PACED
            assert paced.retry_ms is not None and paced.retry_ms > book.now
            book.now = paced.retry_ms
        with pool.reserve(a, request) as retry:
            assert isinstance(retry, raft.SnapshotTicket)
            pool.close()
            assert retry.publish(b"\0\x07") == edit
        with (
            pytest.raises(RuntimeError, match="open snapshot pool"),
            pool.reserve(a, request),
        ):
            pytest.fail("A closed pool accepted a new job")


def test_shared_slot(book: Book, pool: raft.SnapshotPool) -> None:
    def printer(name: str) -> raft.SnapshotSkip | None:
        other = Book(book.directory.parent / name)
        with other.open(create=True) as b:
            other.charge(b)
            with pool.reserve(b, other.request()) as job:
                if isinstance(job, raft.SnapshotSkipped):
                    return job.reason
                return None

    with book.open(create=True) as a, ThreadPoolExecutor(1) as worker:
        book.charge(a)
        with pool.reserve(a, book.request()) as active:
            assert isinstance(active, raft.SnapshotTicket)
            a.close()
            assert (
                worker.submit(printer, "north").result()
                is raft.SnapshotSkip.FULL
            )
            with pytest.raises(RuntimeError, match="stopped"):
                active.publish(b"\0\x07")
        assert worker.submit(printer, "south").result() is None


def test_transfer_rate(book: Book) -> None:
    rate = raft.SnapshotRate(4096, 68 << 20)
    with book.open(create=True) as a:
        for invalid in (
            raft.SnapshotRate(0, 68 << 20),
            raft.SnapshotRate(1, 4096),
        ):
            with pytest.raises(ValueError):
                a.pace_snapshot_transfers(invalid)
        with pytest.raises(OverflowError):
            a.pace_snapshot_transfers(raft.SnapshotRate(1 << 64, 68 << 20))

        a.pace_snapshot_transfers(rate)
        with pytest.raises(ValueError, match="repeated"):
            a.pace_snapshot_transfers(rate)
        book.charge(a)
        a.snapshot(b"\x00\x07")

    with book.open(create=False) as back:
        back.pace_snapshot_transfers(rate)
        assert book.total == 7 and back.diagnostics.last_restore is not None


def test_bad_inputs(book: Book, pool: raft.SnapshotPool) -> None:
    with pytest.raises(TypeError):
        copy.copy(pool)
    with pytest.raises(ValueError):
        slots(raft.SnapshotRate(0, 0))
    with book.open(create=True) as a:
        book.charge(a)
        request = book.request()
        with pytest.raises(TypeError):
            pool.reserve(a, replace(request, free_bytes=False))
        with pytest.raises(OverflowError):
            pool.reserve(a, replace(request, host_bytes=1 << 64))
        with pytest.raises(OverflowError):
            pool.reserve(
                a, replace(request, grace=raft.SnapshotGrace(1 << 64, 1))
            )
        with (
            pytest.raises(ValueError),
            pool.reserve(a, replace(request, grace=raft.SnapshotGrace(1, 0))),
        ):
            pytest.fail("A grace period needs a positive byte limit")

        request = replace(request, grace=raft.SnapshotGrace(50, 4096))
        with (
            pytest.raises(ValueError),
            pool.reserve(a, replace(request, block_bytes=0)),
        ):
            pytest.fail("The volume has no block size")
        with pool.reserve(a, request) as job:
            assert isinstance(job, raft.SnapshotTicket)
            (book.directory / "quorumkit/image").mkdir()
            with pytest.raises(RuntimeError, match="stopped"):
                job.publish(b"\0\x07")
        assert a.diagnostics.stopped
        assert a.latest_snapshot_save is not None
        assert a.latest_snapshot_save.result is raft.SaveResult.UNCHANGED
        assert a.latest_snapshot_save.trigger is raft.SnapshotAction.ENTRIES
