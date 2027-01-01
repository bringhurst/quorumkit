"""Does a save that raised PermissionError still count after restart?"""

import concurrent.futures
import copy
import struct
import sys
import zlib
from collections.abc import Callable

import pytest
from invalid import rejects

from quorumkit import abd

if sys.version_info >= (3, 12):
    from typing import override
else:
    from typing_extensions import override


def read_value(peer: abd.Register) -> bytes:
    """A one-peer read must complete during the call that starts it."""
    result = peer.begin_read().completed
    assert isinstance(result, abd.ReadResult)
    return result.value


def to(step: abd.Step, peer: int) -> bytes:
    return next(packet.data for packet in step.outgoing if packet.to == peer)


class Disk(abd.MemoryStore):
    def __init__(self) -> None:
        super().__init__()
        self.before: Callable[[], None] | None = None
        self.after: Callable[[], None] | None = None

    @override
    def save(self, image: abd.Image) -> None:
        if self.before:
            self.before()

        super().save(image)
        if self.after:
            self.after()


def cut() -> None:
    raise PermissionError("Lost contact with the disk")


class TestRegister:
    def setup_method(self) -> None:
        self.boards = abd.Options(
            name=b"sign", peers=3, writer=0, initial=b"Gale"
        )
        self.one = abd.Options(name=b"door", peers=1, writer=0, initial=b"Gale")
        self.a = Disk()
        self.b = Disk()

    def test_frozen_read_and_retry(self) -> None:
        with (
            self.boards.create(0, self.a) as a,
            self.boards.create(1, self.b) as b,
        ):
            with pytest.raises(PermissionError):
                b.begin_write(b"Steve")
            update = a.begin_write(b"Steve\0")
            query = b.begin_read()
            querying = b.status
            assert querying.phase == abd.Phase.QUERY
            with pytest.raises(abd.BusyError):
                b.begin_read()
            assert b.retry().outgoing == query.outgoing

            report = a.receive(1, to(query, 0))
            assert a.status.pending == update.started
            assert b.receive(2, to(report, 1)).outgoing == ()
            assert b.receive(0, b"x").outgoing == ()
            first = b.receive(0, to(report, 1))
            copying = b.status
            assert copying.phase == abd.Phase.COPY

            ack = b.receive(0, to(update, 1))
            assert update.started is not None
            assert a.receive(1, to(ack, 0)).completed == abd.WriteReceipt(
                update.started, abd.Tag(1, 0)
            )
            second = a.begin_write(b"Shirley")
            b.receive(0, to(second, 1))
            assert b.status.local == abd.Tag(2, 0)
            assert b.retry().outgoing == first.outgoing

            saved = a.receive(1, to(first, 0))
            assert query.started is not None
            assert b.receive(0, to(saved, 1)).completed == abd.ReadResult(
                query.started, abd.Tag(1, 0), b"Steve\x00"
            )
            assert b.receive(0, to(saved, 1)).completed is None
            assert b.status.pending is None
            assert b.status.phase == abd.Phase.IDLE

    def test_concurrent_writers_and_lost_reply(self) -> None:
        boards = abd.Options(
            name=b"doors", peers=2, writer="all", initial=b"Gale"
        )
        with boards.create(0, self.a) as a, boards.create(1, self.b) as b:
            left = a.begin_write(b"Steve")
            right = b.begin_write(b"Shirley")
            assert a.status.phase == abd.Phase.QUERY

            report_a = a.receive(1, to(right, 0))
            report_b = b.receive(0, to(left, 1))
            update_a = a.receive(1, to(report_b, 0))
            update_b = b.receive(0, to(report_a, 1))
            assert a.status.local == abd.Tag(1, 0)
            assert b.status.local == abd.Tag(1, 1)

            late = b.receive(0, to(update_a, 1))
            ack = a.receive(1, to(update_b, 0))
            receipt = b.receive(0, to(ack, 1)).completed
            assert isinstance(receipt, abd.WriteReceipt)
            assert receipt.tag == abd.Tag(1, 1)

        with boards.reopen(0, self.a) as a, boards.reopen(1, self.b) as b:
            query = a.begin_write(b"\0\xff")
            report = b.receive(0, to(query, 1))
            update = a.receive(1, to(report, 0))
            assert a.receive(1, to(late, 0)).completed is None
            assert a.status.pending == abd.Request(0, 2)

            ack = b.receive(0, to(update, 1))
            assert a.receive(1, to(ack, 0)).completed == abd.WriteReceipt(
                abd.Request(0, 2), abd.Tag(2, 0)
            )

    def test_cut_before_and_after_the_write(self) -> None:
        for published in (False, True):
            disk = Disk()
            with self.one.create(0, disk) as peer:
                if published:
                    disk.after = cut
                else:
                    disk.before = cut

                with pytest.raises(abd.SaveError) as failure:
                    peer.begin_write(b"Steve")
                assert isinstance(failure.value.__cause__, PermissionError)
                with pytest.raises(RuntimeError):
                    peer.retry()
                with pytest.raises(RuntimeError):
                    _ = peer.status

            disk.before = disk.after = None
            with self.one.reopen(0, disk) as peer:
                read = peer.begin_read()
                assert read.started == abd.Request(0, 2 if published else 1)
                assert isinstance(read.completed, abd.ReadResult)
                assert read.started == read.completed.request
                assert read.completed.value == (
                    b"Steve" if published else b"Gale"
                )

    def test_failed_read_and_failed_creation(self) -> None:
        self.a.after = cut
        with pytest.raises(abd.SaveError):
            self.one.create(0, self.a).__enter__()
        with pytest.raises(FileExistsError):
            self.one.create(0, self.a).__enter__()
        with self.one.reopen(0, self.a) as peer:
            with pytest.raises(abd.SaveError):
                peer.begin_read()
            with pytest.raises(RuntimeError):
                peer.begin_read()

        self.a.after = None
        with self.one.reopen(0, self.a) as peer:
            assert peer.begin_read().started == abd.Request(0, 2)

    def test_ownership(self) -> None:
        with self.one.create(0, self.a) as peer:
            other = self.one.reopen(0, self.a)
            with pytest.raises(RuntimeError):
                other.__enter__()
            other.close()
            with pytest.raises(RuntimeError):
                self.one.reopen(0, self.a).__enter__()
            with pytest.raises(RuntimeError):
                peer.__enter__()
            with pytest.raises(TypeError):
                copy.copy(peer)
            with pytest.raises(TypeError):
                copy.deepcopy(peer)

            with concurrent.futures.ThreadPoolExecutor(max_workers=1) as pool:
                for event in (peer.begin_read, peer.close):
                    with pytest.raises(RuntimeError):
                        pool.submit(event).result()

            def nested() -> None:
                with pytest.raises(RuntimeError):
                    peer.begin_read()
                with pytest.raises(RuntimeError):
                    peer.close()

            self.a.before = nested
            assert peer.begin_read().started == abd.Request(0, 1)
            peer.close()
            with pytest.raises(RuntimeError):
                peer.begin_read()

    def test_reject_bad_image_and_identity(self) -> None:
        missing = self.one.reopen(0, self.a)
        with pytest.raises(FileNotFoundError):
            missing.__enter__()
        with self.one.create(0, self.a) as peer:
            peer.begin_write(b"Steve")

        saved = self.a.load()
        assert saved is not None
        with pytest.raises(OSError):
            self.boards.reopen(0, self.a).__enter__()
        assert self.a.load() == saved
        self.a.save(abd.Image(saved.generation + 1, saved.data))
        with pytest.raises(OSError):
            self.one.reopen(0, self.a).__enter__()

    def test_last_peer_and_maximum_value(self) -> None:
        boards = abd.Options(name=b"sign", peers=64, writer=0, initial=b"Gale")
        with boards.create(0, self.a) as peer:
            query = peer.begin_read()
            assert [p.to for p in query.outgoing] == list(range(1, 64))

        large = b"\0\xff" * 32768
        boards = abd.Options(
            name=b"a" * 255,
            peers=1,
            writer="all",
            initial=large,
            encoding=b"b" * 255,
        )
        with boards.create(0, self.b) as peer:
            for value in (large, b"", large):
                peer.begin_write(value)
                assert read_value(peer) == value

        with boards.reopen(0, self.b) as peer:
            assert read_value(peer) == large

    @pytest.mark.parametrize("writer", [-1, 1 << 64, (1 << 64) - 1, True, 3])
    def test_no_wrap_or_accidental_multi_writer(self, writer: int) -> None:
        boards = abd.Options(
            name=b"sign", peers=3, writer=writer, initial=b"Gale"
        )
        with pytest.raises((ValueError, TypeError, OverflowError)):
            boards.create(0, self.a)
        assert self.a.load() is None

    @pytest.mark.parametrize("writer", [None, "0"])
    def test_reject_unknown_writer(self, writer: object) -> None:
        def create(number: int) -> None:
            boards = abd.Options(
                name=b"sign", peers=3, writer=number, initial=b"Gale"
            )
            boards.create(0, self.a)

        rejects("Choose a writer", create, writer)
        assert self.a.load() is None

    @pytest.mark.parametrize("value", [bytearray(b"Gale"), "Gale"])
    def test_reject_non_bytes_before_admission(self, value: object) -> None:
        with self.boards.create(0, self.a) as peer:
            rejects("Encode the value as bytes", peer.begin_write, value)
            assert peer.begin_read().started == abd.Request(0, 1)

    def test_request_limits(self) -> None:
        with self.boards.create(0, self.a) as peer:
            with pytest.raises(OverflowError):
                peer.receive(1 << 64, b"")
            with pytest.raises(TypeError):
                peer.receive(False, b"")
            with pytest.raises(ValueError):
                peer.begin_write(bytes(65537))
            assert peer.begin_read().started == abd.Request(0, 1)

    def test_lost_owner_cannot_unlock_its_replacement(self) -> None:
        with self.one.create(0, self.a) as old:
            self.a.after = cut
            with pytest.raises(abd.SaveError):
                old.begin_read()
            self.a.after = None

            with self.one.reopen(0, self.a) as replacement:
                old.close()
                another = self.one.reopen(0, self.a)
                with pytest.raises(RuntimeError):
                    another.__enter__()
                assert replacement.begin_read().started == abd.Request(0, 2)

    def test_stop_at_the_failed_save_even_on_a_busy_error(self) -> None:
        def fail() -> None:
            raise abd.BusyError("disk busy")

        with self.one.create(0, self.a) as peer:
            self.a.before = fail
            with pytest.raises(abd.SaveError) as failure:
                peer.begin_write(b"Steve")
            assert isinstance(failure.value.__cause__, abd.BusyError)
            with pytest.raises(RuntimeError):
                peer.retry()

        self.a.before = None
        with self.one.reopen(0, self.a) as peer:
            assert read_value(peer) == b"Gale"

    def test_interrupt_after_publication(self) -> None:
        def interrupt() -> None:
            raise KeyboardInterrupt

        with self.one.create(0, self.a) as peer:
            self.a.after = interrupt
            with pytest.raises(KeyboardInterrupt):
                peer.begin_write(b"Steve")
            with pytest.raises(RuntimeError):
                peer.retry()

        self.a.after = None
        with self.one.reopen(0, self.a) as peer:
            assert read_value(peer) == b"Steve"

    def test_conflict_stops_the_peer(self) -> None:
        with (
            self.boards.create(0, self.a) as a,
            self.boards.create(1, self.b) as b,
        ):
            packet = to(a.begin_write(b"Steve"), 1)
            b.receive(0, packet)
            saved = self.b.load()
            damaged = packet[:-1] + b"x"
            with pytest.raises(abd.ConflictError):
                b.receive(0, damaged)
            with pytest.raises(RuntimeError):
                b.retry()
            assert self.b.load() == saved

    @pytest.mark.parametrize(
        "value",
        [
            pytest.param(b"Steve\0", id="trailing-zero"),
            pytest.param(b"", id="empty"),
            pytest.param(b"\xff" * 65536, id="full"),
        ],
    )
    def test_exact_packet_and_image(self, value: bytes) -> None:
        def field(data: bytes) -> bytes:
            return struct.pack(">I", len(data)) + data

        def word(n: int) -> bytes:
            return struct.pack(">Q", n)

        header = (
            field(b"sign")
            + word(3)
            + word(0)
            + field(b"bytes")
            + field(b"Gale")
            + word(0)
        )
        cell = word(1) + word(0) + field(value)
        packet = field(b"Abd1") + header + b"\x03" + word(0) + word(1) + cell
        disk = field(b"AbdDisk1") + header + word(2) + word(1) + word(1) + cell

        with self.boards.create(0, self.a) as peer:
            update = peer.begin_write(value)
            assert to(update, 1) == packet
            assert self.a.load() == abd.Image(
                2, disk + word(zlib.adler32(disk))
            )
