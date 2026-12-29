"""Can Ada's late sale end up on Bo's receipt? Repeat the C crash schedule."""

import concurrent.futures
import copy
import dataclasses

import pytest

from quorumkit import raft


def sell(total: int, price: int) -> raft.Transition[int, int]:
    return raft.Transition(state=total + price, result=total + price)


def till(voters=3, seed=42):
    return raft.Simulation(
        initial=0, commands=raft.INT64, apply=sell, voters=voters, seed=seed
    )


class TestRaft:
    def sales(self, seed):
        with till(seed=seed) as shop:
            with pytest.raises(TimeoutError):
                shop.wait_for_leader(timeout_ms=1)
            leader = shop.wait_for_leader()
            ada = leader.submit(3)
            assert ada.result == 3
            assert leader.read_with_quorum() == 3

            stopped = leader.crash()
            with pytest.raises(ValueError):
                leader.submit(4)
            with pytest.raises(ValueError):
                shop.voter(leader.number)

            replacement = shop.wait_for_leader()
            assert leader.number != replacement.number
            assert replacement.read_with_quorum() == 3
            bo = replacement.submit(2)
            assert bo.result == 5
            assert bo.position.index > ada.position.index
            assert bo.position.term > ada.position.term

            cashier = stopped.restart()
            assert cashier.number == leader.number
            assert cashier.read_at_least(bo.position) == 5
            assert cashier.read_at_least(ada.position) == 5
            with pytest.raises(ValueError):
                stopped.restart()
            with pytest.raises(ValueError):
                leader.read_at_least(bo.position)
            with pytest.raises(ValueError):
                leader.crash()

            return leader.number, replacement.number, bo.position.index

    def test_repeat_election_and_replay(self):
        for seed in (0, 1, 42, (1 << 64) - 1):
            assert self.sales(seed) == self.sales(seed)

    def test_one_millisecond_is_too_short_to_cancel_a_sale(self):
        with till() as shop:
            leader = shop.wait_for_leader()
            with pytest.raises(raft.OutcomeUnknownError):
                leader.submit(3, timeout_ms=1)

            bo = leader.submit(2)
            assert bo.result == 5
            assert leader.read_with_quorum() == 5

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
            assert ada.result is None
            with pytest.raises(raft.OutcomeUnknownError):
                leader.submit(2, timeout_ms=1)

            # Wait for a third order that never comes. All three voters
            # apply the first two orders before this read times out.
            future = dataclasses.replace(
                ada.position, index=ada.position.index + 2
            )
            with pytest.raises(TimeoutError):
                leader.read_at_least(future, timeout_ms=1000)
            assert sorted(sales) == [2, 2, 2, 3, 3, 3]
            assert leader.read_with_quorum() == 5

    def test_refusal_after_losing_both_followers(self):
        with till(seed=17) as shop:
            leader = shop.wait_for_leader()
            for number in range(3):
                if number != leader.number:
                    shop.voter(number).crash()

            with pytest.raises(TimeoutError):
                leader.read_with_quorum(timeout_ms=100)
            with pytest.raises(raft.OutcomeUnknownError):
                leader.submit(3, timeout_ms=100)
            with pytest.raises(raft.NotLeaderError):
                leader.read_with_quorum()
            with pytest.raises(raft.NotLeaderError):
                leader.submit(2)
            with pytest.raises(TimeoutError):
                shop.wait_for_leader()

    def test_keep_positions_with_their_shop(self):
        with till(1) as left, till(1) as right:
            ada = left.wait_for_leader().submit(3)
            cashier = right.wait_for_leader()
            bo = cashier.submit(2)
            assert ada.position != bo.position
            with pytest.raises(ValueError):
                cashier.read_at_least(ada.position)

            wrong = dataclasses.replace(bo.position, term=bo.position.term + 1)
            with pytest.raises(ValueError):
                cashier.read_at_least(wrong)
            future = dataclasses.replace(
                bo.position, index=bo.position.index + 1
            )
            with pytest.raises(TimeoutError):
                cashier.read_at_least(future, timeout_ms=1)

            left.close()
            with pytest.raises(RuntimeError):
                left.wait_for_leader()
            assert cashier.read_at_least(bo.position) == 2
            assert cashier.submit(5).result == 7

        with pytest.raises(RuntimeError):
            cashier.read_with_quorum()
        with pytest.raises(RuntimeError):
            right.__enter__()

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
                assert shop.voter(number).read_at_least(ada.position) == [
                    "Steve\x00🌕"
                ]

            former = leader.crash().restart()
            assert former.read_at_least(ada.position) == ["Steve\x00🌕"]

    def test_binary_limits(self):
        def replace(old, new):
            return raft.Transition(state=new, result=old)

        with raft.Simulation(
            initial=b"Moon", commands=raft.BYTES, apply=replace
        ) as shop:
            leader = shop.wait_for_leader()
            full = b"\0\xff" * 32_768
            with pytest.raises(ValueError):
                leader.submit(full + b"!")
            with pytest.raises(TypeError):
                leader.submit(bytearray(full))
            assert leader.submit(b"").result == b"Moon"
            assert leader.submit(full).result == b""
            assert leader.read_with_quorum() == full

    def test_application_failure_stops_every_voter(self):
        def fail(total, price):
            raise ArithmeticError("till jammed")

        with raft.Simulation(
            initial=0, commands=raft.INT64, apply=fail
        ) as shop:
            leader = shop.wait_for_leader()
            with pytest.raises(raft.ApplicationError) as failure:
                leader.submit(3)

            assert isinstance(failure.value.__cause__, ArithmeticError)
            with pytest.raises(RuntimeError):
                leader.read_with_quorum()
            with pytest.raises(RuntimeError):
                shop.voter(0)

    def test_failure_decoding_a_committed_command(self):
        def decode(data):
            raise ValueError("unreadable name")

        commands = raft.Codec(str.encode, decode)
        with raft.Simulation(initial="", commands=commands, apply=sell) as shop:
            leader = shop.wait_for_leader()
            with pytest.raises(raft.ApplicationError):
                leader.submit("Steve")
            with pytest.raises(RuntimeError):
                leader.submit("Shirley")

    def test_interrupt_during_application(self):
        def interrupt(total, price):
            raise KeyboardInterrupt

        with raft.Simulation(
            initial=0, commands=raft.INT64, apply=interrupt
        ) as shop:
            leader = shop.wait_for_leader()
            with pytest.raises(KeyboardInterrupt):
                leader.submit(1)
            with pytest.raises(RuntimeError):
                leader.read_with_quorum()

    def test_failed_encoding_leaves_the_voter_ready(self):
        with till(1) as shop:
            leader = shop.wait_for_leader()
            for price in (True, "3", 1.5):
                with pytest.raises(TypeError):
                    leader.submit(price)
            for price in (1 << 63, -(1 << 63) - 1):
                with pytest.raises(OverflowError):
                    leader.submit(price)

            assert leader.submit(-(1 << 63)).result == -(1 << 63)
            assert leader.submit((1 << 63) - 1).result == -1

    def test_reentry_from_the_application_and_codec(self):
        def record(total, price):
            with pytest.raises(RuntimeError):
                shop.wait_for_leader()
            with pytest.raises(RuntimeError):
                shop.close()
            return sell(total, price)

        def encode(price):
            with pytest.raises(RuntimeError):
                leader.submit(8)
            return bytes([price])

        amounts = raft.Codec(encode, lambda data: data[0])
        with raft.Simulation(initial=0, commands=amounts, apply=record) as shop:
            leader = shop.wait_for_leader()
            assert leader.submit(3).result == 3
            assert leader.read_with_quorum() == 3

    def test_one_owner(self):
        with till() as shop, concurrent.futures.ThreadPoolExecutor(1) as pool:
            leader = shop.wait_for_leader()
            with pytest.raises(TypeError):
                copy.copy(shop)
            with pytest.raises(TypeError):
                copy.deepcopy(shop)
            with pytest.raises(RuntimeError):
                pool.submit(shop.close).result()
            with pytest.raises(RuntimeError):
                pool.submit(leader.submit, 3).result()
            assert leader.read_with_quorum() == 0

    def test_check_integers_before_passing_to_c(self):
        with pytest.raises(ValueError):
            till(voters=0)
        with pytest.raises(ValueError):
            till(voters=65)
        with pytest.raises(TypeError):
            till(voters=True)
        with pytest.raises(OverflowError):
            till(seed=-1)

        with till(64) as shop:
            leader = shop.wait_for_leader()
            with pytest.raises(ValueError):
                shop.voter(64)
            with pytest.raises(ValueError):
                leader.submit(1, timeout_ms=0)
            with pytest.raises(ValueError):
                leader.read_with_quorum(timeout_ms=60_001)
            with pytest.raises(TypeError):
                leader.submit(2, timeout_ms=True)

            ada = leader.submit(3, timeout_ms=60_000)
            voter = shop.voter(63)
            for number in (-1, 1 << 64, (1 << 64) + ada.position.index):
                with pytest.raises(OverflowError):
                    till(voters=number)
                with pytest.raises(OverflowError):
                    shop.voter(number)
                with pytest.raises(OverflowError):
                    leader.submit(4, timeout_ms=number)
                bad = dataclasses.replace(ada.position, index=number)
                with pytest.raises(OverflowError):
                    voter.read_at_least(bad)

            assert voter.read_at_least(ada.position) == 3
