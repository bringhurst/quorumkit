"""A and B elect A with C unplugged. Which replies can A count?"""

import copy
import dataclasses
import sys
import unittest
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
from tempfile import TemporaryDirectory

from quorumkit import raft
from quorumkit._native import path

SUFFIX = "dylib" if sys.platform == "darwin" else "so"
LIVE = path.with_name(f"libquorumkit_raft_peer.{SUFFIX}").is_file()


@unittest.skipUnless(LIVE, "SDK has no live voter")
class PeerTest(unittest.TestCase):
    def setUp(self):
        directory = TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name)
        self.now = 10
        self.orders = {"a": [], "b": []}

    def peer(self, local="a", bootstrap=None, **options):
        return raft.Peer(
            "moon",
            local,
            self.root / local,
            bootstrap=bootstrap,
            clock_ms=lambda: self.now,
            apply=options.pop("apply", self.orders[local].append),
            **options,
        )

    def advance(self, peer):
        self.now = peer.status.deadline_ms
        peer.tick()

    def test_directory_owner_and_snapshot(self):
        images = []
        with self.peer(bootstrap=["a"], restore=images.append) as a:
            self.assertRaises(OSError, self.peer().__enter__)
            self.assertRaises(RuntimeError, a.__enter__)
            self.assertRaises(TypeError, copy.copy, a)
            with ThreadPoolExecutor(1) as other:
                for call in (a.close, a.tick, a.take_requests):
                    self.assertRaises(RuntimeError, other.submit(call).result)

            self.assertRaises(raft.NotLeaderError, a.propose, 1, b"Steve")
            self.advance(a)
            term = a.status.term
            self.assertTrue(a.status.leader_ready)
            self.assertRaises(raft.NotLeaderError, a.propose, term - 1, b"")

            first = a.propose(term, b"")
            sale = a.propose(term, b"S\0\xff")
            self.assertEqual(
                self.orders["a"],
                [raft.Entry(first, b""), raft.Entry(sale, b"S\0\xff")],
            )
            a.snapshot(b"\0image")

        self.assertRaises(RuntimeError, a.tick)
        self.assertRaises(OSError, self.peer(bootstrap=["a"]).__enter__)
        self.assertRaises(raft.ApplicationError, self.peer().__enter__)
        with self.peer(restore=images.append) as reopened:
            self.assertEqual(images, [raft.Entry(sale, b"\0image")])
            self.assertEqual(reopened.status.applied, sale.index)

        (self.root / "a/quorumkit/identity.v1").write_bytes(b"bad")
        self.assertRaises(OSError, self.peer().__enter__)
        self.assertRaises(OSError, self.peer(bootstrap=["a"]).__enter__)

    def test_invalid_arguments(self):
        for names in ([], "a", ["a", "a"], ["b"], ["a", "a\0b"], ["a"] * 513):
            with self.assertRaises(ValueError), self.peer(bootstrap=names):
                self.fail("Opened a bad roster")

        for name in ("", "a\0", "é" * 129):
            self.assertRaises(
                ValueError, raft.Peer, name, "a", self.root, apply=print
            )
        self.assertRaises(
            ValueError, raft.Peer, "moon", "a", "bad\0path", apply=print
        )
        self.assertFalse((self.root / "a").exists())

        with self.peer(bootstrap=["a"]) as a:
            self.now -= 1
            self.assertRaises(ValueError, a.tick)
            self.advance(a)
            self.assertRaises(ValueError, a.snapshot, b"image")
            self.assertRaises(TypeError, a.propose, True, b"")
            self.assertRaises(TypeError, a.propose, a.status.term, "Steve")
            for term in (-1, 1 << 64):
                self.assertRaises(OverflowError, a.propose, term, b"")

            self.now = 1 << 64
            self.assertRaises(OverflowError, a.tick)
            self.assertEqual(a.status.applied, 1)

    def test_connect_before_the_first_event(self):
        with self.peer(bootstrap=["a"]) as a:
            self.assertRaises(ValueError, a.step, 0)
            for wait in (-1, 1 << 32):
                self.assertRaises(OverflowError, a.step, wait)
            self.assertRaises(TypeError, a.step, False)

            for timeout in (0, 60001, 1 << 32):
                self.assertRaises(
                    ValueError, a.connect, self.root, timeout_ms=timeout
                )
            for directory in ("", "a\0b"):
                self.assertRaises(
                    ValueError, a.connect, directory, timeout_ms=500
                )

            tls = path.with_name(f"libquorumkit_transport.{SUFFIX}").is_file()
            with self.assertRaises(OSError if tls else ImportError):
                a.connect(self.root / "missing", timeout_ms=500)

            self.advance(a)
            with self.assertRaisesRegex(RuntimeError, "before the first"):
                a.connect(self.root, timeout_ms=500)
            self.assertTrue(a.status.leader_ready)

        self.assertRaises(RuntimeError, a.step)

    def test_stop_on_failed_application(self):
        def failed(entry):
            self.assertRaises(RuntimeError, a.close)
            self.assertRaises(RuntimeError, a.tick)
            raise ValueError("bad price")

        with self.peer(bootstrap=["a"], apply=failed) as a:
            self.advance(a)
            with self.assertRaises(raft.ApplicationError) as failure:
                a.propose(a.status.term, b"3")
            self.assertIsInstance(failure.exception.__cause__, ValueError)
            self.assertRaises(RuntimeError, a.take_requests)

        with self.peer() as a:
            self.advance(a)
            self.assertEqual([sale.data for sale in self.orders["a"]], [b"3"])

    def test_interrupt_closes_only_one_voter(self):
        def interrupted(entry):
            raise KeyboardInterrupt

        with (
            self.peer(bootstrap=["a"], apply=interrupted) as a,
            self.peer("b", ["b"]) as b,
        ):
            self.advance(a)
            self.assertRaises(KeyboardInterrupt, a.propose, a.status.term, b"3")
            self.assertRaises(RuntimeError, a.tick)

            self.now = max(self.now, b.status.deadline_ms)
            b.tick()
            b.propose(b.status.term, b"5")
            self.assertEqual(self.orders["b"][0].data, b"5")

    def test_failed_snapshot_stops_the_voter(self):
        with self.peer(bootstrap=["a"], restore=self.fail) as a:
            self.advance(a)
            a.propose(a.status.term, b"Steve")
            (self.root / "a/quorumkit/image").mkdir()

            self.assertRaises(RuntimeError, a.snapshot, b"Steve")
            self.assertRaises(RuntimeError, a.tick)

    def to_b(self, a):
        b, c = a.take_requests()
        self.assertEqual((b.destination, c.destination), ("b", "c"))
        self.assertNotEqual(b.number, c.number)
        a.complete(c, "c", b"")
        return b

    def exchange(self, a, b):
        call = self.to_b(a)
        self.assertRaises(ValueError, b.receive, "c", call.data)
        reply = b.receive("a", call.data)
        self.assertRaises(ValueError, a.complete, call, "c", reply)
        a.complete(call, "b", reply)
        a.complete(call, "b", reply)

    def test_late_reply_and_follower_recovery(self):
        voters = ["a", "b", "c"]
        with self.peer("a", voters) as a, self.peer("b", voters) as b:
            self.advance(a)
            old = self.to_b(a)
            late = b.receive("a", old.data)

        with self.peer() as a, self.peer("b") as b:
            self.assertRaises(ValueError, b.receive, "a", b"")
            self.advance(a)
            self.assertRaises(ValueError, a.complete, old, "b", late)
            bad = dataclasses.replace(old, number=1 << 64)
            self.assertRaises(OverflowError, a.complete, bad, "b", late)

            for _ in range(3):
                self.exchange(a, b)
            self.assertTrue(a.status.leader_ready)
            position = a.propose(a.status.term, b"Steve")
            self.assertEqual(self.orders["a"], [])
            self.exchange(a, b)

            self.assertEqual(self.orders["a"], [raft.Entry(position, b"Steve")])
            self.assertEqual(self.orders["b"], [])
            b.close()
            with self.peer("b") as reopened:
                self.advance(a)
                self.exchange(a, reopened)
                self.assertEqual(self.orders["b"], self.orders["a"])


@unittest.skipIf(LIVE, "SDK includes live voters")
class DefaultTest(unittest.TestCase):
    def test_missing_library(self):
        with self.assertRaisesRegex(ImportError, "QUORUMKIT_BUILD_BRAFT"):
            raft.Peer("moon", "a", "unused", apply=print)
