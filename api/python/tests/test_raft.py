"""What total does Bob see if Alice times out and her payment commits?"""

import concurrent.futures
import copy
import dataclasses

import pytest
from invalid import rejects

from quorumkit import raft


def collect(total: int, fee: int) -> raft.Transition[int, int]:
    return raft.Transition(state=total + fee, result=total + fee)


def fee_book(voters: int = 3, seed: int = 42) -> raft.Simulation[int, int, int]:
    return raft.Simulation(
        initial=0, commands=raft.INT64, apply=collect, voters=voters, seed=seed
    )


class TestRaft:
    def payments(self, seed: int) -> tuple[int, int, int]:
        with fee_book(seed=seed) as group:
            with pytest.raises(TimeoutError):
                group.wait_for_leader(timeout_ms=1)
            leader = group.wait_for_leader()
            alice = leader.submit(3)
            assert alice.result == 3
            assert leader.read_with_quorum() == 3

            stopped = leader.crash()
            with pytest.raises(ValueError):
                leader.submit(4)
            with pytest.raises(ValueError):
                group.voter(leader.number)

            replacement = group.wait_for_leader()
            assert leader.number != replacement.number
            assert replacement.read_with_quorum() == 3
            bob = replacement.submit(2)
            assert bob.result == 5
            assert bob.position.index > alice.position.index
            assert bob.position.term > alice.position.term

            voter = stopped.restart()
            assert voter.number == leader.number
            assert voter.read_at_least(bob.position) == 5
            assert voter.read_at_least(alice.position) == 5
            with pytest.raises(ValueError):
                stopped.restart()
            with pytest.raises(ValueError):
                leader.read_at_least(bob.position)
            with pytest.raises(ValueError):
                leader.crash()

            return leader.number, replacement.number, bob.position.index

    def test_repeat_election_and_replay(self) -> None:
        for seed in (0, 1, 42, (1 << 64) - 1):
            assert self.payments(seed) == self.payments(seed)

    def test_catch_up_from_a_snapshot_then_reopen(self) -> None:
        restored: list[int] = []

        def decode(data: bytes) -> int:
            total = raft.INT64.decode(data)
            restored.append(total)
            return total

        with raft.Simulation(
            initial=0,
            commands=raft.INT64,
            snapshots=raft.Codec(raft.INT64.encode, decode),
            apply=collect,
        ) as group:
            leader = group.wait_for_leader()
            stopped = group.voter((leader.number + 1) % 3).crash()
            first = leader.submit(7)
            leader.save_snapshot()
            with pytest.raises(ValueError):
                leader.save_snapshot()
            next_fee = leader.submit(2)

            back = stopped.restart()
            assert back.read_at_least(next_fee.position) == 9
            assert restored == [7]
            reopened = back.crash().restart()
            with pytest.raises(ValueError):
                back.save_snapshot()
            assert reopened.read_at_least(first.position) == 7
            assert reopened.read_at_least(next_fee.position) == 9
            assert restored == [7, 7]
            reopened.save_snapshot()
            assert reopened.crash().restart().read_at_least(first.position) == 9
            assert restored == [7, 7, 9]

    def test_failed_restore_stops_the_group(self) -> None:
        def fail(data: bytes) -> int:
            raise ValueError("Unreadable book")

        with raft.Simulation(
            initial=0,
            commands=raft.INT64,
            snapshots=raft.Codec(raft.INT64.encode, fail),
            apply=collect,
        ) as group:
            leader = group.wait_for_leader()
            leader.submit(7)
            leader.save_snapshot()
            stopped = leader.crash()
            with pytest.raises(raft.ApplicationError) as failure:
                stopped.restart()
            assert isinstance(failure.value.__cause__, ValueError)
            with pytest.raises(RuntimeError):
                group.wait_for_leader()

    def test_one_millisecond_is_too_short_to_cancel_a_payment(self) -> None:
        with fee_book() as group:
            leader = group.wait_for_leader()
            with pytest.raises(raft.OutcomeUnknownError):
                leader.submit(3, timeout_ms=1)

            assert group.packets_in_flight > 0
            bob = leader.submit(2)
            assert bob.result == 5
            assert leader.read_with_quorum() == 5

    def test_a_timeout_still_applies_earlier_payments(self) -> None:
        payments: list[int] = []

        def record(total: int, fee: int) -> raft.Transition[int, None]:
            payments.append(fee)
            return raft.Transition(state=total + fee, result=None)

        with raft.Simulation(
            initial=0, commands=raft.INT64, apply=record
        ) as group:
            leader = group.wait_for_leader()
            alice = leader.submit(3)
            assert alice.result is None
            with pytest.raises(raft.OutcomeUnknownError):
                leader.submit(2, timeout_ms=1)

            # Wait for a third payment that never comes. All three voters
            # apply the first two payments before this read times out.
            future = dataclasses.replace(
                alice.position, index=alice.position.index + 2
            )
            with pytest.raises(TimeoutError):
                leader.read_at_least(future, timeout_ms=1000)
            assert sorted(payments) == [2, 2, 2, 3, 3, 3]
            assert leader.read_with_quorum() == 5

    def test_refusal_after_losing_both_followers(self) -> None:
        with fee_book(seed=17) as group:
            leader = group.wait_for_leader()
            for number in range(3):
                if number != leader.number:
                    group.voter(number).crash()

            with pytest.raises(TimeoutError):
                leader.read_with_quorum(timeout_ms=100)
            with pytest.raises(raft.OutcomeUnknownError):
                leader.submit(3, timeout_ms=100)
            with pytest.raises(raft.NotLeaderError):
                leader.read_with_quorum()
            with pytest.raises(raft.NotLeaderError):
                leader.submit(2)
            with pytest.raises(TimeoutError):
                group.wait_for_leader()

    def test_keep_positions_with_their_group(self) -> None:
        with fee_book(1) as left, fee_book(1) as right:
            alice = left.wait_for_leader().submit(3)
            voter = right.wait_for_leader()
            bob = voter.submit(2)
            assert alice.position != bob.position
            with pytest.raises(ValueError):
                voter.read_at_least(alice.position)

            wrong = dataclasses.replace(
                bob.position, term=bob.position.term + 1
            )
            with pytest.raises(ValueError):
                voter.read_at_least(wrong)
            future = dataclasses.replace(
                bob.position, index=bob.position.index + 1
            )
            with pytest.raises(TimeoutError):
                voter.read_at_least(future, timeout_ms=1)

            left.close()
            with pytest.raises(RuntimeError):
                left.wait_for_leader()
            assert voter.read_at_least(bob.position) == 2
            assert voter.submit(5).result == 7

        with pytest.raises(RuntimeError):
            voter.read_with_quorum()
        with pytest.raises(RuntimeError):
            right.__enter__()

    def test_each_voter_and_each_reader_gets_a_copy(self) -> None:
        def record(
            book: list[str], payment: str
        ) -> raft.Transition[list[str], list[str]]:
            book.append(payment)
            return raft.Transition(state=book, result=book)

        empty: list[str] = []
        with raft.Simulation(
            initial=empty, commands=raft.UTF8, apply=record
        ) as group:
            empty.append("Outside")
            leader = group.wait_for_leader()
            alice = leader.submit("Steve\0🪿")
            alice.result.append("Outside")
            leader.read_with_quorum().clear()

            for number in range(3):
                assert group.voter(number).read_at_least(alice.position) == [
                    "Steve\x00🪿"
                ]

            former = leader.crash().restart()
            assert former.read_at_least(alice.position) == ["Steve\x00🪿"]

    @pytest.mark.parametrize(
        "invalid",
        [bytearray(b"\0\xff" * 32_768), "Dave"],
        ids=["mutable", "text"],
    )
    def test_binary_limits(self, invalid: object) -> None:
        def replace(old: bytes, new: bytes) -> raft.Transition[bytes, bytes]:
            return raft.Transition(state=new, result=old)

        with raft.Simulation(
            initial=b"Dave", commands=raft.BYTES, apply=replace
        ) as group:
            leader = group.wait_for_leader()
            full = b"\0\xff" * 32_768
            with pytest.raises(ValueError):
                leader.submit(full + b"!")
            rejects("Encode the command as bytes", leader.submit, invalid)
            assert leader.submit(b"").result == b"Dave"
            assert leader.submit(full).result == b""
            assert leader.read_with_quorum() == full

    def test_application_failure_stops_every_voter(self) -> None:
        def fail(total: int, fee: int) -> raft.Transition[int, int]:
            raise ArithmeticError("fee book full")

        with raft.Simulation(
            initial=0, commands=raft.INT64, apply=fail
        ) as group:
            leader = group.wait_for_leader()
            with pytest.raises(raft.ApplicationError) as failure:
                leader.submit(3)

            assert isinstance(failure.value.__cause__, ArithmeticError)
            with pytest.raises(RuntimeError):
                leader.read_with_quorum()
            with pytest.raises(RuntimeError):
                group.voter(0)

    def test_failure_decoding_a_committed_command(self) -> None:
        def decode(data: bytes) -> str:
            raise ValueError("unreadable name")

        def rename(old: str, new: str) -> raft.Transition[str, str]:
            return raft.Transition(state=new, result=old)

        commands = raft.Codec(str.encode, decode)
        with raft.Simulation(
            initial="", commands=commands, apply=rename
        ) as group:
            leader = group.wait_for_leader()
            with pytest.raises(raft.ApplicationError):
                leader.submit("Steve")
            with pytest.raises(RuntimeError):
                leader.submit("Shirley")

    def test_interrupt_during_application(self) -> None:
        def interrupt(total: int, fee: int) -> raft.Transition[int, int]:
            raise KeyboardInterrupt

        with raft.Simulation(
            initial=0, commands=raft.INT64, apply=interrupt
        ) as group:
            leader = group.wait_for_leader()
            with pytest.raises(KeyboardInterrupt):
                leader.submit(1)
            with pytest.raises(RuntimeError):
                leader.read_with_quorum()

    def test_failed_encoding_leaves_the_voter_ready(self) -> None:
        with fee_book(1) as group:
            leader = group.wait_for_leader()
            for invalid in (True, "3", 1.5):
                rejects("Expected an integer", leader.submit, invalid)
            for fee in (1 << 63, -(1 << 63) - 1):
                with pytest.raises(OverflowError):
                    leader.submit(fee)

            assert leader.submit(-(1 << 63)).result == -(1 << 63)
            assert leader.submit((1 << 63) - 1).result == -1

    def test_reentry_from_the_application_and_codec(self) -> None:
        def record(total: int, fee: int) -> raft.Transition[int, int]:
            with pytest.raises(RuntimeError):
                group.wait_for_leader()
            with pytest.raises(RuntimeError):
                group.close()
            return collect(total, fee)

        def encode(fee: int) -> bytes:
            with pytest.raises(RuntimeError):
                leader.submit(8)
            return bytes([fee])

        amounts = raft.Codec(encode, lambda data: data[0])
        with raft.Simulation(
            initial=0, commands=amounts, apply=record
        ) as group:
            leader = group.wait_for_leader()
            assert leader.submit(3).result == 3
            assert leader.read_with_quorum() == 3

    def test_one_owner(self) -> None:
        with (
            fee_book() as group,
            concurrent.futures.ThreadPoolExecutor(1) as pool,
        ):
            leader = group.wait_for_leader()
            with pytest.raises(TypeError):
                copy.copy(group)
            with pytest.raises(TypeError):
                copy.deepcopy(group)
            with pytest.raises(RuntimeError):
                pool.submit(group.close).result()
            with pytest.raises(RuntimeError):
                pool.submit(leader.submit, 3).result()
            assert leader.read_with_quorum() == 0

    def test_check_integers_before_passing_to_c(self) -> None:
        with pytest.raises(ValueError):
            fee_book(voters=0)
        with pytest.raises(ValueError):
            fee_book(voters=65)
        with pytest.raises(TypeError):
            fee_book(voters=True)
        with pytest.raises(OverflowError):
            fee_book(seed=-1)

        with fee_book(64) as group:
            leader = group.wait_for_leader()
            with pytest.raises(ValueError):
                group.voter(64)
            with pytest.raises(ValueError):
                leader.submit(1, timeout_ms=0)
            with pytest.raises(ValueError):
                leader.read_with_quorum(timeout_ms=60_001)
            with pytest.raises(TypeError):
                leader.submit(2, timeout_ms=True)

            alice = leader.submit(3, timeout_ms=60_000)
            voter = group.voter(63)
            for number in (-1, 1 << 64, (1 << 64) + alice.position.index):
                with pytest.raises(OverflowError):
                    fee_book(voters=number)
                with pytest.raises(OverflowError):
                    group.voter(number)
                with pytest.raises(OverflowError):
                    leader.submit(4, timeout_ms=number)
                bad = dataclasses.replace(alice.position, index=number)
                with pytest.raises(OverflowError):
                    voter.read_at_least(bad)

            assert voter.read_at_least(alice.position) == 3
