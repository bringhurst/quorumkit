"""Can B and C charge the next fee after losing A and the archive?

One installed host builds A. Two others join over TLS. Reopen their
files with the same Python application for the handoff and restart.
"""

import asyncio
import threading
import time
from collections.abc import Callable
from contextlib import ExitStack
from dataclasses import dataclass, field
from pathlib import Path

import pytest
from backup_client import ORIGINAL, Book
from backup_pairs import run
from records import check_import, check_recovered
from voters import enroll, launch, reports

from quorumkit import raft

GROUP = "fees-east"
RETRY = bytes([41, 7])
NEXT = bytes([43, 1])
TEN = bytes([3]) + ORIGINAL[1:] + NEXT + bytes([10])


@dataclass
class Drill:
    """Elapsed times in this process. The approval and site are fixtures."""

    start: int = field(default_factory=time.monotonic_ns)
    times: dict[str, int] = field(default_factory=dict)

    def mark(self, stage: str) -> None:
        assert stage not in self.times
        self.times[stage] = (time.monotonic_ns() - self.start) // 1_000_000


@dataclass
class Till:
    book: Book = field(default_factory=Book)
    results: dict[raft.LogPosition, int] = field(default_factory=dict)
    restores: int = 0

    def prepare(self, image: raft.Entry) -> Callable[[], None]:
        assert not self.restores and image.data in (ORIGINAL, TEN)
        candidate = Book.decode(image.data)

        def activate() -> None:
            self.book = candidate
            self.restores += 1

        return activate

    def apply(self, entry: raft.Entry) -> None:
        assert self.restores == 1 and entry.data in (NEXT, RETRY)
        request, fee = entry.data
        assert entry.position not in self.results
        self.results[entry.position] = self.book.charge(request, fee)


@dataclass
class Desk:
    peer: raft.Peer
    till: Till


def reopen(stack: ExitStack, root: Path, local: str) -> Desk:
    disk = root / ("restore/seed" if local == "a" else f"log-{local}")
    till = Till()
    peer = stack.enter_context(
        raft.Peer(
            GROUP,
            local,
            disk,
            apply=till.apply,
            prepare_restore=till.prepare,
            snapshot_format="receipts/1",
        )
    )
    assert till.restores == 1
    peer.connect(root / local, timeout_ms=9000)
    return Desk(peer, till)


@dataclass
class Group:
    desks: dict[str, Desk]
    deadline: float

    def step(self) -> None:
        if time.monotonic() >= self.deadline:
            raise TimeoutError("Recovery stopped before the next receipt")
        for desk in self.desks.values():
            desk.peer.step(5)

    def leader(self) -> Desk:
        while True:
            for desk in self.desks.values():
                if desk.peer.status.leader_ready:
                    return desk
            self.step()

    def membership(self, peer: raft.Peer, voters: str) -> raft.Membership:
        read = peer.read_membership(peer.status.term)
        while (view := peer.check_membership(read)) is None:
            self.step()
        assert view.stable and view.group == GROUP
        assert view.voters == tuple(voters)
        return view

    def read(self, leader: Desk) -> bytes:
        read = leader.peer.begin_read(leader.peer.status.term)
        while not leader.peer.check_read(read):
            self.step()
        return leader.till.book.encode()

    def write(self, leader: Desk, fee: bytes) -> raft.Applied[int]:
        voter = leader.peer
        with voter.queue_write(
            voter.status.term, fee, deadline_ms=int(self.deadline * 1000)
        ) as request:
            voter.start_write(request)
            while (
                reply := voter.check_write(
                    request, leader.till.results.__getitem__
                )
            ) is None:
                self.step()
        return reply

    def wait(self, cut: raft.CommitPosition) -> None:
        while not all(
            desk.peer.has_applied(cut) for desk in self.desks.values()
        ):
            self.step()


def open_group(stack: ExitStack, root: Path, peers: str) -> Group:
    return Group(
        {local: reopen(stack, root, local) for local in peers},
        time.monotonic() + 30,
    )


def promote(root: Path, finished: threading.Event, drill: Drill) -> None:
    # Only A owns a seed. Each learner starts without any old votes.
    with ExitStack() as stack:
        group = open_group(stack, root, "a")
        leader = group.leader()
        peer = leader.peer
        assert group.read(leader) == ORIGINAL
        assert peer.status.term == 3
        drill.mark("seed_quorum")
        with pytest.raises(ValueError):
            peer.has_applied(
                raft.CommitPosition("fees", raft.LogPosition(8, 21))
            )

        for voters, learner, prior, final in [
            ("a", "b", 1, 4),
            ("ab", "c", 4, 6),
        ]:
            approved = group.membership(peer, voters)
            assert approved.configuration_index == prior
            change = peer.add_voter(learner, approved)
            while (receipt := peer.check_change(change)) is None:
                group.step()
            assert receipt == raft.CommitPosition(
                GROUP, raft.LogPosition(3, final)
            )
            drill.mark(f"promoted_{learner}")

        view = group.membership(peer, "abc")
        assert view.configuration_index == view.applied == 6
        while not finished.is_set():
            group.step()


async def join(
    root: Path, learners: dict[str, list[str]], drill: Drill
) -> None:
    for local in learners:
        assert not (root / f"log-{local}").exists()
    finished = threading.Event()
    async with (
        asyncio.timeout(35),
        launch(learners, root) as voters,
        asyncio.TaskGroup() as tasks,
    ):
        tasks.create_task(asyncio.to_thread(promote, root, finished, drill))
        try:
            assert await reports(voters) == {"b": "Ready 9", "c": "Ready 9"}
        finally:
            finished.set()


def handoff(root: Path, drill: Drill) -> None:
    # Reopen B and C alone. Neither the old site nor A can serve a read.
    assert not (root / "site").exists()
    with ExitStack() as stack:
        group = open_group(stack, root, "bc")
        leader = group.leader()
        view = group.membership(leader.peer, "abc")
        assert view.configuration_index == 6 and view.term >= 4
        assert group.read(leader) == ORIGINAL
        drill.mark("handoff")

        # Only this disposable drill submits a new charge during handoff.
        payment = group.write(leader, NEXT)
        assert payment.result == 10
        group.desks["a"] = reopen(stack, root, "a")
        group.wait(payment.commit)
        assert all(d.till.book.encode() == TEN for d in group.desks.values())
        drill.mark("caught_up")

        retry = group.write(leader, RETRY)
        assert retry.result == 7 and group.read(leader) == TEN
        group.wait(retry.commit)
        drill.mark("retry")
        for desk in group.desks.values():
            assert desk.till.book.encode() == TEN
            assert desk.till.results == {
                payment.commit.position: 10,
                retry.commit.position: 7,
            }
            desk.peer.snapshot(desk.till.book.encode())

    position = retry.commit.position
    check_recovered(root, position.term, position.index, TEN)
    with ExitStack() as stack:
        restarted = open_group(stack, root, "abc")
        for desk in restarted.desks.values():
            assert desk.till.book.encode() == TEN and not desk.till.results
        leader = restarted.leader()
        assert restarted.read(leader) == TEN
        assert (
            restarted.membership(leader.peer, "abc").configuration_index
            == position.index
        )


def exercise(root: Path, worker: str, programs: dict[str, list[str]]) -> None:
    drill = Drill()
    run([worker], "--prepare", root)
    drill.mark("verified")
    assert not (root / "site").exists()
    cut = run(programs["a"], "seed", root)
    assert cut == b"fees 8 21 fees-east 2 1\n"
    check_import(root)
    drill.mark("seed_published")
    enroll(root)
    learners = {peer: [*programs[peer], "learn"] for peer in "bc"}
    asyncio.run(join(root, learners, drill))
    drill.mark("all_applied")
    check_import(root, joined=True)
    handoff(root, drill)
    drill.mark("restarted")
    print(
        "Covered fees through 21. Later work unknown. Elapsed ms:", drill.times
    )
