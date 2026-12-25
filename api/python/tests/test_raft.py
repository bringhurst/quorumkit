"""Can Ada's late sale end up on Bo's receipt? Repeat the C crash schedule."""

import concurrent.futures
import copy
import dataclasses
import unittest

from quorumkit import raft


def sell(total: int, price: int) -> raft.Transition[int, int]:
    return raft.Transition(state=total + price, result=total + price)


def till(voters=3, seed=42):
    return raft.Simulation(
        initial=0, commands=raft.INT64, apply=sell, voters=voters, seed=seed
    )


class RaftTest(unittest.TestCase):
    def sales(self, seed):
        with till(seed=seed) as shop:
            self.assertRaises(TimeoutError, shop.wait_for_leader, timeout_ms=1)
            leader = shop.wait_for_leader()
            ada = leader.submit(3)
            self.assertEqual(ada.result, 3)
            self.assertEqual(leader.read_with_quorum(), 3)

            stopped = leader.crash()
            self.assertRaises(ValueError, leader.submit, 4)
            self.assertRaises(ValueError, shop.voter, leader.number)

            replacement = shop.wait_for_leader()
            self.assertNotEqual(leader.number, replacement.number)
            self.assertEqual(replacement.read_with_quorum(), 3)
            bo = replacement.submit(2)
            self.assertEqual(bo.result, 5)
            self.assertGreater(bo.position.index, ada.position.index)
            self.assertGreater(bo.position.term, ada.position.term)

            cashier = stopped.restart()
            self.assertEqual(cashier.number, leader.number)
            self.assertEqual(cashier.read_at_least(bo.position), 5)
            self.assertEqual(cashier.read_at_least(ada.position), 5)
            self.assertRaises(ValueError, stopped.restart)
            self.assertRaises(ValueError, leader.read_at_least, bo.position)
            self.assertRaises(ValueError, leader.crash)

            return leader.number, replacement.number, bo.position.index

    def test_repeat_election_and_replay(self):
        for seed in (0, 1, 42, (1 << 64) - 1):
            self.assertEqual(self.sales(seed), self.sales(seed))

    def test_one_millisecond_is_too_short_to_cancel_a_sale(self):
        with till() as shop:
            leader = shop.wait_for_leader()
            self.assertRaises(
                raft.OutcomeUnknownError, leader.submit, 3, timeout_ms=1
            )

            bo = leader.submit(2)
            self.assertEqual(bo.result, 5)
            self.assertEqual(leader.read_with_quorum(), 5)

    def test_a_timeout_still_applies_earlier_sales(self):
        sales = []

        def record(total, price):
            sales.append(price)
            return raft.Transition(state=total + price, result=None)

        with raft.Simulation(
            initial=0, commands=raft.INT64, apply=record
        ) as shop:
            leader = shop.wait_for_leader()
            ada = leader.submit(3)
            self.assertIsNone(ada.result)
            self.assertRaises(
                raft.OutcomeUnknownError, leader.submit, 2, timeout_ms=1
            )

            # Wait for a third order that never comes. All three voters
            # apply the first two orders before this read times out.
            future = dataclasses.replace(
                ada.position, index=ada.position.index + 2
            )
            self.assertRaises(
                TimeoutError, leader.read_at_least, future, timeout_ms=1000
            )
            self.assertCountEqual(sales, [3, 2] * 3)
            self.assertEqual(leader.read_with_quorum(), 5)

    def test_refusal_after_losing_both_followers(self):
        with till(seed=17) as shop:
            leader = shop.wait_for_leader()
            for number in range(3):
                if number != leader.number:
                    shop.voter(number).crash()

            self.assertRaises(
                TimeoutError, leader.read_with_quorum, timeout_ms=100
            )
            self.assertRaises(
                raft.OutcomeUnknownError, leader.submit, 3, timeout_ms=100
            )
            self.assertRaises(raft.NotLeaderError, leader.read_with_quorum)
            self.assertRaises(raft.NotLeaderError, leader.submit, 2)
            self.assertRaises(TimeoutError, shop.wait_for_leader)

    def test_keep_positions_with_their_shop(self):
        with till(1) as left, till(1) as right:
            ada = left.wait_for_leader().submit(3)
            cashier = right.wait_for_leader()
            bo = cashier.submit(2)
            self.assertNotEqual(ada.position, bo.position)
            self.assertRaises(ValueError, cashier.read_at_least, ada.position)

            wrong = dataclasses.replace(bo.position, term=bo.position.term + 1)
            self.assertRaises(ValueError, cashier.read_at_least, wrong)
            future = dataclasses.replace(
                bo.position, index=bo.position.index + 1
            )
            self.assertRaises(
                TimeoutError, cashier.read_at_least, future, timeout_ms=1
            )

            left.close()
            self.assertRaises(RuntimeError, left.wait_for_leader)
            self.assertEqual(cashier.read_at_least(bo.position), 2)
            self.assertEqual(cashier.submit(5).result, 7)

        self.assertRaises(RuntimeError, cashier.read_with_quorum)
        self.assertRaises(RuntimeError, right.__enter__)

    def test_each_voter_and_each_reader_gets_a_copy(self):
        def record(book, sale):
            book.append(sale)
            return raft.Transition(state=book, result=book)

        empty = []
        with raft.Simulation(
            initial=empty, commands=raft.UTF8, apply=record
        ) as shop:
            empty.append("Outside")
            leader = shop.wait_for_leader()
            ada = leader.submit("Steve\0🌕")
            ada.result.append("Outside")
            leader.read_with_quorum().clear()

            for number in range(3):
                self.assertEqual(
                    shop.voter(number).read_at_least(ada.position),
                    ["Steve\0🌕"],
                )

            former = leader.crash().restart()
            self.assertEqual(former.read_at_least(ada.position), ["Steve\0🌕"])

    def test_binary_limits(self):
        def replace(old, new):
            return raft.Transition(state=new, result=old)

        with raft.Simulation(
            initial=b"Moon", commands=raft.BYTES, apply=replace
        ) as shop:
            leader = shop.wait_for_leader()
            full = b"\0\xff" * 32_768
            self.assertRaises(ValueError, leader.submit, full + b"!")
            self.assertRaises(TypeError, leader.submit, bytearray(full))
            self.assertEqual(leader.submit(b"").result, b"Moon")
            self.assertEqual(leader.submit(full).result, b"")
            self.assertEqual(leader.read_with_quorum(), full)

    def test_application_failure_stops_every_voter(self):
        def fail(total, price):
            raise ArithmeticError("till jammed")

        with raft.Simulation(
            initial=0, commands=raft.INT64, apply=fail
        ) as shop:
            leader = shop.wait_for_leader()
            with self.assertRaises(raft.ApplicationError) as failure:
                leader.submit(3)

            self.assertIsInstance(failure.exception.__cause__, ArithmeticError)
            self.assertRaises(RuntimeError, leader.read_with_quorum)
            self.assertRaises(RuntimeError, shop.voter, 0)

    def test_failure_decoding_a_committed_command(self):
        def decode(data):
            raise ValueError("unreadable name")

        commands = raft.Codec(str.encode, decode)
        with raft.Simulation(initial="", commands=commands, apply=sell) as shop:
            leader = shop.wait_for_leader()
            self.assertRaises(raft.ApplicationError, leader.submit, "Steve")
            self.assertRaises(RuntimeError, leader.submit, "Shirley")

    def test_interrupt_during_application(self):
        def interrupt(total, price):
            raise KeyboardInterrupt

        with raft.Simulation(
            initial=0, commands=raft.INT64, apply=interrupt
        ) as shop:
            leader = shop.wait_for_leader()
            self.assertRaises(KeyboardInterrupt, leader.submit, 1)
            self.assertRaises(RuntimeError, leader.read_with_quorum)

    def test_failed_encoding_leaves_the_voter_ready(self):
        with till(1) as shop:
            leader = shop.wait_for_leader()
            for price in (True, "3", 1.5):
                self.assertRaises(TypeError, leader.submit, price)
            for price in (1 << 63, -(1 << 63) - 1):
                self.assertRaises(OverflowError, leader.submit, price)

            self.assertEqual(leader.submit(-(1 << 63)).result, -(1 << 63))
            self.assertEqual(leader.submit((1 << 63) - 1).result, -1)

    def test_reentry_from_the_application_and_codec(self):
        def record(total, price):
            self.assertRaises(RuntimeError, shop.wait_for_leader)
            self.assertRaises(RuntimeError, shop.close)
            return sell(total, price)

        def encode(price):
            self.assertRaises(RuntimeError, leader.submit, 8)
            return bytes([price])

        amounts = raft.Codec(encode, lambda data: data[0])
        with raft.Simulation(initial=0, commands=amounts, apply=record) as shop:
            leader = shop.wait_for_leader()
            self.assertEqual(leader.submit(3).result, 3)
            self.assertEqual(leader.read_with_quorum(), 3)

    def test_one_owner(self):
        with till() as shop, concurrent.futures.ThreadPoolExecutor(1) as pool:
            leader = shop.wait_for_leader()
            self.assertRaises(TypeError, copy.copy, shop)
            self.assertRaises(TypeError, copy.deepcopy, shop)
            self.assertRaises(RuntimeError, pool.submit(shop.close).result)
            self.assertRaises(
                RuntimeError, pool.submit(leader.submit, 3).result
            )
            self.assertEqual(leader.read_with_quorum(), 0)

    def test_check_integers_before_passing_to_c(self):
        self.assertRaises(ValueError, till, voters=0)
        self.assertRaises(ValueError, till, voters=65)
        self.assertRaises(TypeError, till, voters=True)
        self.assertRaises(OverflowError, till, seed=-1)

        with till(64) as shop:
            leader = shop.wait_for_leader()
            self.assertRaises(ValueError, shop.voter, 64)
            self.assertRaises(ValueError, leader.submit, 1, timeout_ms=0)
            self.assertRaises(
                ValueError, leader.read_with_quorum, timeout_ms=60_001
            )
            self.assertRaises(TypeError, leader.submit, 2, timeout_ms=True)

            ada = leader.submit(3, timeout_ms=60_000)
            voter = shop.voter(63)
            for number in (-1, 1 << 64, (1 << 64) + ada.position.index):
                self.assertRaises(OverflowError, till, voters=number)
                self.assertRaises(OverflowError, shop.voter, number)
                self.assertRaises(
                    OverflowError, leader.submit, 4, timeout_ms=number
                )
                bad = dataclasses.replace(ada.position, index=number)
                self.assertRaises(OverflowError, voter.read_at_least, bad)

            self.assertEqual(voter.read_at_least(ada.position), 3)
