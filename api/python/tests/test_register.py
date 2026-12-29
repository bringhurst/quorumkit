"""Does a save that raised PermissionError still count after restart?"""

import concurrent.futures
import copy
import struct
import unittest
import zlib

from quorumkit import abd


def to(step, peer):
    return next(packet.data for packet in step.outgoing if packet.to == peer)


class Disk(abd.MemoryStore):
    def __init__(self):
        super().__init__()
        self.before = None
        self.after = None

    def save(self, image):
        if self.before:
            self.before()

        super().save(image)
        if self.after:
            self.after()


def cut():
    raise PermissionError("Lost contact with the disk")


class RegisterTest(unittest.TestCase):
    def setUp(self):
        self.boards = abd.Options(
            name=b"sign", peers=3, writer=0, initial=b"Gale"
        )
        self.one = abd.Options(name=b"door", peers=1, writer=0, initial=b"Gale")
        self.a = Disk()
        self.b = Disk()

    def test_frozen_read_and_retry(self):
        with (
            self.boards.create(0, self.a) as a,
            self.boards.create(1, self.b) as b,
        ):
            self.assertRaises(PermissionError, b.begin_write, b"Steve")
            update = a.begin_write(b"Steve\0")
            query = b.begin_read()
            self.assertEqual(b.status.phase, abd.Phase.QUERY)
            self.assertRaises(abd.BusyError, b.begin_read)
            self.assertEqual(b.retry().outgoing, query.outgoing)

            report = a.receive(1, to(query, 0))
            self.assertEqual(a.status.pending, update.started)
            self.assertEqual(b.receive(2, to(report, 1)).outgoing, ())
            self.assertEqual(b.receive(0, b"x").outgoing, ())
            first = b.receive(0, to(report, 1))
            self.assertEqual(b.status.phase, abd.Phase.COPY)

            ack = b.receive(0, to(update, 1))
            self.assertEqual(
                a.receive(1, to(ack, 0)).completed,
                abd.WriteReceipt(update.started, abd.Tag(1, 0)),
            )
            second = a.begin_write(b"Shirley")
            b.receive(0, to(second, 1))
            self.assertEqual(b.status.local, abd.Tag(2, 0))
            self.assertEqual(b.retry().outgoing, first.outgoing)

            saved = a.receive(1, to(first, 0))
            self.assertEqual(
                b.receive(0, to(saved, 1)).completed,
                abd.ReadResult(query.started, abd.Tag(1, 0), b"Steve\0"),
            )
            self.assertIsNone(b.receive(0, to(saved, 1)).completed)
            self.assertIsNone(b.status.pending)
            self.assertEqual(b.status.phase, abd.Phase.IDLE)

    def test_concurrent_writers_and_lost_reply(self):
        boards = abd.Options(
            name=b"doors", peers=2, writer="all", initial=b"Gale"
        )
        with boards.create(0, self.a) as a, boards.create(1, self.b) as b:
            left = a.begin_write(b"Steve")
            right = b.begin_write(b"Shirley")
            self.assertEqual(a.status.phase, abd.Phase.QUERY)

            report_a = a.receive(1, to(right, 0))
            report_b = b.receive(0, to(left, 1))
            update_a = a.receive(1, to(report_b, 0))
            update_b = b.receive(0, to(report_a, 1))
            self.assertEqual(a.status.local, abd.Tag(1, 0))
            self.assertEqual(b.status.local, abd.Tag(1, 1))

            late = b.receive(0, to(update_a, 1))
            ack = a.receive(1, to(update_b, 0))
            self.assertEqual(
                b.receive(0, to(ack, 1)).completed.tag, abd.Tag(1, 1)
            )

        with boards.reopen(0, self.a) as a, boards.reopen(1, self.b) as b:
            query = a.begin_write(b"\0\xff")
            report = b.receive(0, to(query, 1))
            update = a.receive(1, to(report, 0))
            self.assertIsNone(a.receive(1, to(late, 0)).completed)
            self.assertEqual(a.status.pending, abd.Request(0, 2))

            ack = b.receive(0, to(update, 1))
            self.assertEqual(
                a.receive(1, to(ack, 0)).completed,
                abd.WriteReceipt(abd.Request(0, 2), abd.Tag(2, 0)),
            )

    def test_cut_before_and_after_the_write(self):
        for published in (False, True):
            disk = Disk()
            with self.one.create(0, disk) as peer:
                if published:
                    disk.after = cut
                else:
                    disk.before = cut

                with self.assertRaises(abd.SaveError) as failure:
                    peer.begin_write(b"Steve")
                self.assertIsInstance(
                    failure.exception.__cause__, PermissionError
                )
                self.assertRaises(RuntimeError, peer.retry)
                self.assertRaises(RuntimeError, lambda: peer.status)

            disk.before = disk.after = None
            with self.one.reopen(0, disk) as peer:
                read = peer.begin_read()
                self.assertEqual(
                    read.started, abd.Request(0, 2 if published else 1)
                )
                self.assertEqual(read.started, read.completed.request)
                self.assertEqual(
                    read.completed.value, b"Steve" if published else b"Gale"
                )

    def test_failed_read_and_failed_creation(self):
        self.a.after = cut
        self.assertRaises(abd.SaveError, self.one.create(0, self.a).__enter__)
        self.assertRaises(FileExistsError, self.one.create(0, self.a).__enter__)
        with self.one.reopen(0, self.a) as peer:
            self.assertRaises(abd.SaveError, peer.begin_read)
            self.assertRaises(RuntimeError, peer.begin_read)

        self.a.after = None
        with self.one.reopen(0, self.a) as peer:
            self.assertEqual(peer.begin_read().started.sequence, 2)

    def test_ownership(self):
        with self.one.create(0, self.a) as peer:
            other = self.one.reopen(0, self.a)
            self.assertRaises(RuntimeError, other.__enter__)
            other.close()
            self.assertRaises(
                RuntimeError, self.one.reopen(0, self.a).__enter__
            )
            self.assertRaises(RuntimeError, peer.__enter__)
            self.assertRaises(TypeError, copy.copy, peer)
            self.assertRaises(TypeError, copy.deepcopy, peer)

            with concurrent.futures.ThreadPoolExecutor(max_workers=1) as pool:
                for event in (peer.begin_read, peer.close):
                    self.assertRaises(RuntimeError, pool.submit(event).result)

            def nested():
                self.assertRaises(RuntimeError, peer.begin_read)
                self.assertRaises(RuntimeError, peer.close)

            self.a.before = nested
            self.assertEqual(peer.begin_read().started.sequence, 1)
            peer.close()
            self.assertRaises(RuntimeError, peer.begin_read)

    def test_reject_bad_image_and_identity(self):
        missing = self.one.reopen(0, self.a)
        self.assertRaises(FileNotFoundError, missing.__enter__)
        with self.one.create(0, self.a) as peer:
            peer.begin_write(b"Steve")

        saved = self.a.load()
        self.assertRaises(OSError, self.boards.reopen(0, self.a).__enter__)
        self.assertEqual(self.a.load(), saved)
        self.a.save(abd.Image(saved.generation + 1, saved.data))
        self.assertRaises(OSError, self.one.reopen(0, self.a).__enter__)

    def test_last_peer_and_maximum_value(self):
        boards = abd.Options(name=b"sign", peers=64, writer=0, initial=b"Gale")
        with boards.create(0, self.a) as peer:
            query = peer.begin_read()
            self.assertEqual([p.to for p in query.outgoing], list(range(1, 64)))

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
                self.assertEqual(peer.begin_read().completed.value, value)

        with boards.reopen(0, self.b) as peer:
            self.assertEqual(peer.begin_read().completed.value, large)

    def test_no_wrap_or_accidental_multi_writer(self):
        for writer in (-1, 1 << 64, (1 << 64) - 1, True, None, "0", 3):
            boards = abd.Options(
                name=b"sign", peers=3, writer=writer, initial=b"Gale"
            )
            self.assertRaises(
                (ValueError, TypeError, OverflowError), boards.create, 0, self.a
            )
            self.assertIsNone(self.a.load())

        with self.boards.create(0, self.a) as peer:
            self.assertRaises(OverflowError, peer.receive, 1 << 64, b"")
            self.assertRaises(TypeError, peer.receive, False, b"")
            self.assertRaises(TypeError, peer.begin_write, bytearray(b"Gale"))
            self.assertRaises(ValueError, peer.begin_write, bytes(65537))
            self.assertEqual(peer.begin_read().started.sequence, 1)

    def test_lost_owner_cannot_unlock_its_replacement(self):
        with self.one.create(0, self.a) as old:
            self.a.after = cut
            self.assertRaises(abd.SaveError, old.begin_read)
            self.a.after = None

            with self.one.reopen(0, self.a) as replacement:
                old.close()
                another = self.one.reopen(0, self.a)
                self.assertRaises(RuntimeError, another.__enter__)
                self.assertEqual(replacement.begin_read().started.sequence, 2)

    def test_stop_at_the_failed_save_even_on_a_busy_error(self):
        def fail():
            raise abd.BusyError("disk busy")

        with self.one.create(0, self.a) as peer:
            self.a.before = fail
            with self.assertRaises(abd.SaveError) as failure:
                peer.begin_write(b"Steve")
            self.assertIsInstance(failure.exception.__cause__, abd.BusyError)
            self.assertRaises(RuntimeError, peer.retry)

        self.a.before = None
        with self.one.reopen(0, self.a) as peer:
            self.assertEqual(peer.begin_read().completed.value, b"Gale")

    def test_interrupt_after_publication(self):
        def interrupt():
            raise KeyboardInterrupt

        with self.one.create(0, self.a) as peer:
            self.a.after = interrupt
            self.assertRaises(KeyboardInterrupt, peer.begin_write, b"Steve")
            self.assertRaises(RuntimeError, peer.retry)

        self.a.after = None
        with self.one.reopen(0, self.a) as peer:
            self.assertEqual(peer.begin_read().completed.value, b"Steve")

    def test_conflict_stops_the_peer(self):
        with (
            self.boards.create(0, self.a) as a,
            self.boards.create(1, self.b) as b,
        ):
            packet = to(a.begin_write(b"Steve"), 1)
            b.receive(0, packet)
            saved = self.b.load()
            damaged = packet[:-1] + b"x"
            self.assertRaises(abd.ConflictError, b.receive, 0, damaged)
            self.assertRaises(RuntimeError, b.retry)
            self.assertEqual(self.b.load(), saved)

    def test_exact_packet_and_image(self):
        def field(data):
            return struct.pack(">I", len(data)) + data

        def word(n):
            return struct.pack(">Q", n)

        header = (
            field(b"sign")
            + word(3)
            + word(0)
            + field(b"bytes")
            + field(b"Gale")
            + word(0)
        )
        cell = word(1) + word(0) + field(b"Steve\0")
        packet = field(b"Abd1") + header + b"\x03" + word(0) + word(1) + cell
        disk = field(b"AbdDisk1") + header + word(2) + word(1) + word(1) + cell

        with self.boards.create(0, self.a) as peer:
            update = peer.begin_write(b"Steve\0")
            self.assertEqual(to(update, 1), packet)
            self.assertEqual(
                self.a.load(), abd.Image(2, disk + word(zlib.adler32(disk)))
            )
