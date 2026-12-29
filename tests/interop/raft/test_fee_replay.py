"""Does the front desk replay both fees in the order the voters chose?"""

from pathlib import Path

import pytest

from quorumkit import raft

Book = raft.Simulation[int, int, int]


def collect(total: int, fee: int) -> raft.Transition[int, int]:
    print("apply", total, fee)
    return raft.Transition(state=total + fee, result=total + fee)


def pay(leader: raft.Leader[int, int, int], fee: int) -> raft.Position:
    paid = leader.submit(fee)
    at = paid.position
    print("paid", leader.number, at.term, at.index, paid.result)
    return at


def wait_for_copies(book: Book, at: raft.Position, offline: int | None) -> None:
    for number in range(3):
        if number != offline:
            print("seen", number, book.voter(number).read_at_least(at))


def test_replay(capsys: pytest.CaptureFixture[str]) -> None:
    with Book(initial=0, commands=raft.INT64, apply=collect, seed=42) as book:
        with pytest.raises(TimeoutError):
            book.wait_for_leader(timeout_ms=1)
        print("leader timeout")

        front = book.wait_for_leader()
        wait_for_copies(book, pay(front, 3), None)
        with pytest.raises(TimeoutError):
            front.read_with_quorum(timeout_ms=1)
        print("read timeout")

        # A crash loses the caller's state. The network still owns the packets.
        packets = book.packets_in_flight
        stopped = front.crash()
        assert book.packets_in_flight == packets > 0
        print("crash", front.number, "in flight", packets)

        leader = book.wait_for_leader()
        print("read", leader.number, leader.read_with_quorum())
        bob = pay(leader, 2)
        wait_for_copies(book, bob, front.number)

        back = stopped.restart()
        print("restart", back.number, back.read_at_least(bob))

    expected = Path(__file__).with_name("fees.case").read_text(encoding="ascii")
    assert capsys.readouterr().out == expected
