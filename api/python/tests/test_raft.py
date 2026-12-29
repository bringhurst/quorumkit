"""Can Alice's late payment end up on Bob's receipt? Repeat the C crash schedule."""

import concurrent.futures
import copy
import dataclasses
import unittest

from quorumkit import raft


def collect(total: int, fee: int) -> raft.Transition[int, int]:
    return raft.Transition(state=total + fee, result=total + fee)


def fee_book(voters=3, seed=42):
    return raft.Simulation(
        initial=0, commands=raft.INT64, apply=collect, voters=voters, seed=seed
    )


class RaftTest(unittest.TestCase):
    def payments(self, seed):
        with fee_book(seed=seed) as group:
            self.assertRaises(TimeoutError, group.wait_for_leader, timeout_ms=1)
            leader = group.wait_for_leader()
            alice = leader.submit(3)
            self.assertEqual(alice.result, 3)
            self.assertEqual(leader.read_with_quorum(), 3)

            stopped = leader.crash()
            self.assertRaises(ValueError, leader.submit, 4)
            self.assertRaises(ValueError, group.voter, leader.number)

            replacement = group.wait_for_leader()
            self.assertNotEqual(leader.number, replacement.number)
            self.assertEqual(replacement.read_with_quorum(), 3)
            bob = replacement.submit(2)
            self.assertEqual(bob.result, 5)
            self.assertGreater(bob.position.index, alice.position.index)
            self.assertGreater(bob.position.term, alice.position.term)

            voter = stopped.restart()
            self.assertEqual(voter.number, leader.number)
            self.assertEqual(voter.read_at_least(bob.position), 5)
            self.assertEqual(voter.read_at_least(alice.position), 5)
            self.assertRaises(ValueError, stopped.restart)
            self.assertRaises(ValueError, leader.read_at_least, bob.position)
            self.assertRaises(ValueError, leader.crash)

            return leader.number, replacement.number, bob.position.index

    def test_repeat_election_and_replay(self):
        for seed in (0, 1, 42, (1 << 64) - 1):
            self.assertEqual(self.payments(seed), self.payments(seed))

    def test_one_millisecond_is_too_short_to_cancel_a_payment(self):
        with fee_book() as group:
            leader = group.wait_for_leader()
            self.assertRaises(
                raft.OutcomeUnknownError, leader.submit, 3, timeout_ms=1
            )

            bob = leader.submit(2)
            self.assertEqual(bob.result, 5)
            self.assertEqual(leader.read_with_quorum(), 5)

    def test_a_timeout_still_applies_earlier_payments(self):
        payments = []

        def record(total, fee):
            payments.append(fee)
            return raft.Transition(state=total + fee, result=None)

        with raft.Simulation(
            initial=0, commands=raft.INT64, apply=record
        ) as group:
            leader = group.wait_for_leader()
            alice = leader.submit(3)
            self.assertIsNone(alice.result)
            self.assertRaises(
                raft.OutcomeUnknownError, leader.submit, 2, timeout_ms=1
            )

            # Wait for a third payment that never comes. All three voters
            # apply the first two payments before this read times out.
            future = dataclasses.replace(
                alice.position, index=alice.position.index + 2
            )
            self.assertRaises(
                TimeoutError, leader.read_at_least, future, timeout_ms=1000
            )
            self.assertCountEqual(payments, [3, 2] * 3)
            self.assertEqual(leader.read_with_quorum(), 5)

    def test_refusal_after_losing_both_followers(self):
        with fee_book(seed=17) as group:
            leader = group.wait_for_leader()
            for number in range(3):
                if number != leader.number:
                    group.voter(number).crash()

            self.assertRaises(
                TimeoutError, leader.read_with_quorum, timeout_ms=100
            )
            self.assertRaises(
                raft.OutcomeUnknownError, leader.submit, 3, timeout_ms=100
            )
            self.assertRaises(raft.NotLeaderError, leader.read_with_quorum)
            self.assertRaises(raft.NotLeaderError, leader.submit, 2)
            self.assertRaises(TimeoutError, group.wait_for_leader)

    def test_keep_positions_with_their_group(self):
        with fee_book(1) as left, fee_book(1) as right:
            alice = left.wait_for_leader().submit(3)
            voter = right.wait_for_leader()
            bob = voter.submit(2)
            self.assertNotEqual(alice.position, bob.position)
            self.assertRaises(ValueError, voter.read_at_least, alice.position)

            wrong = dataclasses.replace(
                bob.position, term=bob.position.term + 1
            )
            self.assertRaises(ValueError, voter.read_at_least, wrong)
            future = dataclasses.replace(
                bob.position, index=bob.position.index + 1
            )
            self.assertRaises(
                TimeoutError, voter.read_at_least, future, timeout_ms=1
            )

            left.close()
            self.assertRaises(RuntimeError, left.wait_for_leader)
            self.assertEqual(voter.read_at_least(bob.position), 2)
            self.assertEqual(voter.submit(5).result, 7)

        self.assertRaises(RuntimeError, voter.read_with_quorum)
        self.assertRaises(RuntimeError, right.__enter__)

    def test_each_voter_and_each_reader_gets_a_copy(self):
        def record(book, payment):
            book.append(payment)
            return raft.Transition(state=book, result=book)

        empty = []
        with raft.Simulation(
            initial=empty, commands=raft.UTF8, apply=record
        ) as group:
            empty.append("Outside")
            leader = group.wait_for_leader()
            alice = leader.submit("Steve\0🪿")
            alice.result.append("Outside")
            leader.read_with_quorum().clear()

            for number in range(3):
                self.assertEqual(
                    group.voter(number).read_at_least(alice.position),
                    ["Steve\0🪿"],
                )

            former = leader.crash().restart()
            self.assertEqual(
                former.read_at_least(alice.position), ["Steve\0🪿"]
            )

    def test_binary_limits(self):
        def replace(old, new):
            return raft.Transition(state=new, result=old)

        with raft.Simulation(
            initial=b"Dave", commands=raft.BYTES, apply=replace
        ) as group:
            leader = group.wait_for_leader()
            full = b"\0\xff" * 32_768
            self.assertRaises(ValueError, leader.submit, full + b"!")
            self.assertRaises(TypeError, leader.submit, bytearray(full))
            self.assertEqual(leader.submit(b"").result, b"Dave")
            self.assertEqual(leader.submit(full).result, b"")
            self.assertEqual(leader.read_with_quorum(), full)

    def test_application_failure_stops_every_voter(self):
        def fail(total, fee):
            raise ArithmeticError("fee book full")

        with raft.Simulation(
            initial=0, commands=raft.INT64, apply=fail
        ) as group:
            leader = group.wait_for_leader()
            with self.assertRaises(raft.ApplicationError) as failure:
                leader.submit(3)

            self.assertIsInstance(failure.exception.__cause__, ArithmeticError)
            self.assertRaises(RuntimeError, leader.read_with_quorum)
            self.assertRaises(RuntimeError, group.voter, 0)

    def test_failure_decoding_a_committed_command(self):
        def decode(data):
            raise ValueError("unreadable name")

        commands = raft.Codec(str.encode, decode)
        with raft.Simulation(
            initial="", commands=commands, apply=collect
        ) as group:
            leader = group.wait_for_leader()
            self.assertRaises(raft.ApplicationError, leader.submit, "Steve")
            self.assertRaises(RuntimeError, leader.submit, "Shirley")

    def test_interrupt_during_application(self):
        def interrupt(total, fee):
            raise KeyboardInterrupt

        with raft.Simulation(
            initial=0, commands=raft.INT64, apply=interrupt
        ) as group:
            leader = group.wait_for_leader()
            self.assertRaises(KeyboardInterrupt, leader.submit, 1)
            self.assertRaises(RuntimeError, leader.read_with_quorum)

    def test_failed_encoding_leaves_the_voter_ready(self):
        with fee_book(1) as group:
            leader = group.wait_for_leader()
            for fee in (True, "3", 1.5):
                self.assertRaises(TypeError, leader.submit, fee)
            for fee in (1 << 63, -(1 << 63) - 1):
                self.assertRaises(OverflowError, leader.submit, fee)

            self.assertEqual(leader.submit(-(1 << 63)).result, -(1 << 63))
            self.assertEqual(leader.submit((1 << 63) - 1).result, -1)

    def test_reentry_from_the_application_and_codec(self):
        def record(total, fee):
            self.assertRaises(RuntimeError, group.wait_for_leader)
            self.assertRaises(RuntimeError, group.close)
            return collect(total, fee)

        def encode(fee):
            self.assertRaises(RuntimeError, leader.submit, 8)
            return bytes([fee])

        amounts = raft.Codec(encode, lambda data: data[0])
        with raft.Simulation(
            initial=0, commands=amounts, apply=record
        ) as group:
            leader = group.wait_for_leader()
            self.assertEqual(leader.submit(3).result, 3)
            self.assertEqual(leader.read_with_quorum(), 3)

    def test_one_owner(self):
        with (
            fee_book() as group,
            concurrent.futures.ThreadPoolExecutor(1) as pool,
        ):
            leader = group.wait_for_leader()
            self.assertRaises(TypeError, copy.copy, group)
            self.assertRaises(TypeError, copy.deepcopy, group)
            self.assertRaises(RuntimeError, pool.submit(group.close).result)
            self.assertRaises(
                RuntimeError, pool.submit(leader.submit, 3).result
            )
            self.assertEqual(leader.read_with_quorum(), 0)

    def test_check_integers_before_passing_to_c(self):
        self.assertRaises(ValueError, fee_book, voters=0)
        self.assertRaises(ValueError, fee_book, voters=65)
        self.assertRaises(TypeError, fee_book, voters=True)
        self.assertRaises(OverflowError, fee_book, seed=-1)

        with fee_book(64) as group:
            leader = group.wait_for_leader()
            self.assertRaises(ValueError, group.voter, 64)
            self.assertRaises(ValueError, leader.submit, 1, timeout_ms=0)
            self.assertRaises(
                ValueError, leader.read_with_quorum, timeout_ms=60_001
            )
            self.assertRaises(TypeError, leader.submit, 2, timeout_ms=True)

            alice = leader.submit(3, timeout_ms=60_000)
            voter = group.voter(63)
            for number in (-1, 1 << 64, (1 << 64) + alice.position.index):
                self.assertRaises(OverflowError, fee_book, voters=number)
                self.assertRaises(OverflowError, group.voter, number)
                self.assertRaises(
                    OverflowError, leader.submit, 4, timeout_ms=number
                )
                bad = dataclasses.replace(alice.position, index=number)
                self.assertRaises(OverflowError, voter.read_at_least, bad)

            self.assertEqual(voter.read_at_least(alice.position), 3)
