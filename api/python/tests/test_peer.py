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
        self.entries = {peer: [] for peer in "abcd"}

    def peer(self, local="a", bootstrap=None, **options):
        return raft.Peer(
            "registry",
            local,
            self.root / local,
            bootstrap=bootstrap,
            clock_ms=lambda: self.now,
            apply=options.pop("apply", self.entries[local].append),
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
            edit = a.propose(term, b"S\0\xff")
            self.assertEqual(
                self.entries["a"],
                [raft.Entry(first, b""), raft.Entry(edit, b"S\0\xff")],
            )
            a.snapshot(b"\0image")

        self.assertRaises(RuntimeError, a.tick)
        self.assertRaises(OSError, self.peer(bootstrap=["a"]).__enter__)
        self.assertRaises(raft.ApplicationError, self.peer().__enter__)
        with self.peer(restore=images.append) as reopened:
            self.assertEqual(images, [raft.Entry(edit, b"\0image")])
            self.assertEqual(reopened.status.applied, edit.index)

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
            ValueError, raft.Peer, "registry", "a", "bad\0path", apply=print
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
            self.assertRaises(RuntimeError, a.read_membership, 1)
            raise ValueError("bad fee")

        with self.peer(bootstrap=["a"], apply=failed) as a:
            self.advance(a)
            with self.assertRaises(raft.ApplicationError) as failure:
                a.propose(a.status.term, b"3")
            self.assertIsInstance(failure.exception.__cause__, ValueError)
            self.assertRaises(RuntimeError, a.take_requests)

        with self.peer() as a:
            self.advance(a)
            self.assertEqual([edit.data for edit in self.entries["a"]], [b"3"])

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
            self.assertEqual(self.entries["b"][0].data, b"5")

    def test_failed_snapshot_stops_the_voter(self):
        with self.peer(bootstrap=["a"], restore=self.fail) as a:
            self.advance(a)
            a.propose(a.status.term, b"Steve")
            (self.root / "a/quorumkit/image").mkdir()

            self.assertRaises(RuntimeError, a.snapshot, b"Steve")
            self.assertRaises(RuntimeError, a.tick)

    def deliver(self, a, followers):
        for call in a.take_requests():
            peer = followers.get(call.destination)
            reply = b"" if peer is None else peer.receive("a", call.data)
            a.complete(call, call.destination, reply)

        self.now += 100
        a.tick()

    def finish(self, a, followers, check, ticket):
        for _ in range(20):
            result = check(ticket)
            if result is not None:
                return result
            self.deliver(a, followers)

        self.fail(f"No answer for {ticket}")

    def test_grow_to_four_and_shrink_to_one(self):
        with (
            self.peer(bootstrap=["a"]) as a,
            self.peer("b", join_as_learner=True) as b,
            self.peer("c", join_as_learner=True) as c,
            self.peer("d", join_as_learner=True) as d,
        ):
            followers = {"b": b, "c": c, "d": d}
            self.advance(a)
            term = a.status.term

            def read():
                return self.finish(
                    a, followers, a.check_membership, a.read_membership(term)
                )

            first = current = read()
            self.assertEqual(
                first, raft.Membership("registry", term, 1, 0, ("a",), (), None)
            )
            for name in "bcd":
                add = a.add_voter(name, current)
                receipt = self.finish(a, followers, a.check_change, add)
                before, current = current, read()
                self.assertEqual(current.voters, (*before.voters, name))
                self.assertTrue(current.stable)
                self.assertEqual(current.old_voters, ())
                self.assertIsNone(current.target)
                self.assertEqual(receipt.group, "registry")
                self.assertEqual(
                    receipt.position, raft.LogPosition(term, before.applied + 2)
                )
                self.assertEqual(
                    current.configuration_index, receipt.position.index
                )

            # Shrinking to three still needs a majority of four
            # for the joint entry (Raft §6).
            remove = a.remove_voter("d", current)
            for _ in range(4):
                self.deliver(a, {"b": b})
                self.assertIsNone(a.check_change(remove))
                self.assertEqual(a.status.applied, current.applied)

            del followers["d"]
            receipt = self.finish(a, followers, a.check_change, remove)
            self.assertEqual(receipt.position.index, current.applied + 2)
            current = read()
            self.assertEqual(current.voters, ("a", "b", "c"))

            # A and B can now commit an edit without C or D.
            edit = a.propose(term, b"Steve")
            for _ in range(4):
                self.deliver(a, {"b": b})
            self.assertEqual(self.entries["a"], [raft.Entry(edit, b"Steve")])
            self.assertEqual(self.entries["c"], [])

            for name in "cb":
                change = a.remove_voter(name, current)
                receipt = self.finish(a, followers, a.check_change, change)
                current = read()
                self.assertNotIn(name, current.voters)
                self.assertEqual(
                    receipt.position.index, current.configuration_index
                )

            self.assertEqual(first.voters, current.voters)
            self.assertRaises(
                raft.StaleMembershipError, a.add_voter, "b", first
            )
            last = a.propose(term, b"Shirley")
            self.assertEqual(self.entries["a"][-1].position, last)

        self.entries["a"].clear()
        with self.peer() as reopened:
            self.advance(reopened)
            self.assertTrue(reopened.status.leader_ready)
            self.assertEqual(
                [entry.data for entry in self.entries["a"]],
                [b"Steve", b"Shirley"],
            )
            self.assertRaises(ValueError, reopened.check_change, change)

    def test_stale_approval_and_canceled_attempt(self):
        self.assertRaises(
            ValueError, self.peer, "b", ["b"], join_as_learner=True
        )
        self.assertRaises(TypeError, self.peer, "b", join_as_learner=1)
        with self.peer("b", join_as_learner=True) as b:
            self.advance(b)
            self.assertFalse(b.status.leader_ready)
            self.assertRaises(
                raft.NotLeaderError, b.read_membership, b.status.term
            )

        with self.peer(bootstrap=["a"]) as a, self.peer("b") as b:
            self.advance(a)
            term = a.status.term
            read = a.read_membership(term)
            start = a.check_membership(read)
            self.assertRaises(ValueError, b.check_membership, read)
            self.assertRaises(TypeError, a.add_voter, "b", read)
            self.assertRaises(ValueError, a.remove_voter, "a", start)
            self.assertRaises(ValueError, a.add_voter, "bad\0name", start)
            self.assertRaises(ValueError, a.add_voter, "a", start)

            for voters in ((), ("a", "a"), ("a",) * 513, ("a\0b",)):
                bad = dataclasses.replace(start, voters=voters)
                self.assertRaises(ValueError, a.add_voter, "b", bad)

            bad = dataclasses.replace(start, term=1 << 64)
            self.assertRaises(OverflowError, a.add_voter, "b", bad)

            for wrong in (
                dataclasses.replace(start, group="other"),
                dataclasses.replace(start, term=term + 1),
                dataclasses.replace(start, voters=("x",)),
                dataclasses.replace(start, configuration_index=1),
            ):
                self.assertRaises(
                    raft.StaleMembershipError, a.add_voter, "b", wrong
                )
            self.assertEqual(a.take_requests(), [])

            first = a.add_voter("b", start)
            self.assertIsNone(a.check_change(first))
            self.assertRaises(TypeError, a.check_change, read)
            self.assertRaises(TypeError, a.check_membership, first)
            self.assertRaises(ValueError, b.check_change, first)
            self.assertRaises(raft.BusyError, a.add_voter, "c", start)
            self.assertEqual(a.check_membership(read), start)

            catchup = a.check_membership(a.read_membership(term))
            self.assertFalse(catchup.stable)
            self.assertEqual(catchup.target, ("a", "b"))
            self.assertRaises(
                raft.StaleMembershipError, a.check_membership, read
            )
            self.assertRaises(
                raft.StaleMembershipError, a.add_voter, "c", catchup
            )

            self.now += 10000
            second = a.add_voter("b", start)
            self.assertRaises(raft.OutcomeUnknownError, a.check_change, first)
            receipt = self.finish(a, {"b": b}, a.check_change, second)
            self.assertEqual(receipt.position, raft.LogPosition(term, 3))
            self.assertRaises(raft.OutcomeUnknownError, a.check_change, first)

            read = a.read_membership(term)
            self.assertIsNone(a.check_membership(read))
            pair = self.finish(a, {"b": b}, a.check_membership, read)
            removal = a.remove_voter("a", pair)
            pending = a.read_membership(term)
            self.assertIsNone(a.check_membership(pending))

            self.now += 100
            a.tick()
            self.now += 2000
            a.tick()
            self.assertFalse(a.status.leader_ready)
            self.assertRaises(
                raft.StaleMembershipError, a.check_membership, pending
            )
            self.assertRaises(raft.OutcomeUnknownError, a.check_change, removal)
            self.assertRaises(raft.NotLeaderError, a.remove_voter, "a", pair)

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
            self.assertEqual(self.entries["a"], [])
            self.exchange(a, b)

            self.assertEqual(
                self.entries["a"], [raft.Entry(position, b"Steve")]
            )
            self.assertEqual(self.entries["b"], [])
            b.close()
            with self.peer("b") as reopened:
                self.advance(a)
                self.exchange(a, reopened)
                self.assertEqual(self.entries["b"], self.entries["a"])


@unittest.skipIf(LIVE, "SDK includes live voters")
class DefaultTest(unittest.TestCase):
    def test_missing_library(self):
        with self.assertRaisesRegex(ImportError, "QUORUMKIT_BUILD_BRAFT"):
            raft.Peer("registry", "a", "unused", apply=print)
