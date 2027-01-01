"""Can the south district send while a closed voter still has a packet?"""

import copy
import gc
from concurrent.futures import ThreadPoolExecutor
from dataclasses import dataclass
from pathlib import Path

import pytest
from test_peer import LIVE

from quorumkit import raft

pytestmark = pytest.mark.skipif(not LIVE, reason="SDK has no live voter")


@dataclass
class District:
    root: Path
    now: int = 0

    def voter(self, name: str) -> raft.Peer:
        return raft.Peer(
            self.root.name,
            name,
            self.root / name,
            bootstrap=["a"] if name == "a" else None,
            join_as_learner=name == "b",
            apply=lambda entry: None,
            prepare_restore=lambda image: lambda: None,
            snapshot_format="total/1",
            clock_ms=lambda: self.now,
        )

    def start(self, a: raft.Peer) -> None:
        self.now = 2000
        a.tick()
        term = a.status.term
        assert a.propose(term, b"7").index == 2
        a.snapshot(b"7")

        # B reports an empty log. The next heartbeat needs a snapshot.
        with self.voter("b") as b:
            members = a.check_membership(a.read_membership(term))
            assert members is not None
            a.add_voter("b", members)
            (probe,) = a.take_requests()
            a.complete(probe, "b", b.receive("a", probe.data))

    def tick(self, a: raft.Peer) -> list[raft.Request]:
        self.now += 100
        a.tick()
        return a.take_requests()


def slots() -> raft.TransferPool:
    return raft.TransferPool(
        jobs=1,
        memory_bytes=204 << 20,
        packet_copies=2,
        turn_ms=500,
        shared_ticks=True,
    )


def test_last_packet(tmp_path: Path) -> None:
    north = District(tmp_path / "north")
    south = District(tmp_path / "south")
    with north.voter("a") as a, south.voter("a") as other:
        with slots() as pool:
            a.share_snapshot_transfers(pool)
            other.share_snapshot_transfers(pool)
            with pytest.raises(ValueError, match="attach"):
                other.share_snapshot_transfers(pool)
            with pytest.raises(ValueError, match="attach"):
                other.share_snapshot_installs(pool)
        north.start(a)
        south.start(other)

        (request,) = north.tick(a)
        assert a.snapshot_transfers.encoded == 1
        a.complete(request, "b", b"")
        a.close()
        packet = copy.copy(request)
        del request
        assert south.tick(other) == []
        waiting = other.snapshot_transfers
        assert packet.data and not waiting.encoded

        # Release the last request reference after call and voter close.
        del packet
        gc.collect()
        (retry,) = south.tick(other)
        sent = other.snapshot_transfers
        assert retry.destination == "b" and sent.encoded == 1


def test_receiver_slot(tmp_path: Path) -> None:
    north = District(tmp_path / "north")
    with north.voter("a") as a:
        north.start(a)
        (offer,) = north.tick(a)
        # Reopen B's empty log after the probe. Repeating the packet
        # can acknowledge the same cut without another activation.
        with raft.Peer(
            "north",
            "b",
            north.root / "b",
            apply=lambda entry: None,
            prepare_restore=lambda image: lambda: None,
            snapshot_format="total/1",
            clock_ms=lambda: north.now,
        ) as b:
            with slots() as pool:
                b.share_snapshot_installs(pool)
                with pytest.raises(ValueError, match="attach"):
                    b.share_snapshot_transfers(pool)
            assert b.receive("a", offer.data)
            assert b.receive("a", offer.data)
            seen = b.installations
            assert seen.activated == 1 and seen.covered == 1


def test_discard_unsent(tmp_path: Path) -> None:
    north = District(tmp_path / "north")
    south = District(tmp_path / "south")
    with slots() as pool, north.voter("a") as a, south.voter("a") as other:
        a.share_snapshot_transfers(pool)
        other.share_snapshot_transfers(pool)
        north.start(a)
        south.start(other)
        north.now += 100
        a.tick()
        assert a.snapshot_transfers.encoded == 1
        assert not south.tick(other)
        # Five bytes for the group, two one-byte peer names and the
        # counted route fields occupy 28 bytes outside the checked image.
        cost = 3 * a.snapshot_transfers.request_bytes - 28
        busy = pool.usage
        assert busy == raft.TransferUsage(1, cost, 1, cost, 1)
        a.close()
        gc.collect()
        assert pool.usage == raft.TransferUsage(0, 0, 1, cost, 1)
        assert len(south.tick(other)) == 1
        assert pool.usage == raft.TransferUsage(1, cost, 1, cost, 0)
    assert busy.jobs == 1
    with pytest.raises(RuntimeError, match="stopped"):
        _ = pool.usage


def test_limits_and_owners(tmp_path: Path) -> None:
    with pytest.raises(OverflowError):
        raft.TransferPool(
            jobs=1 << 32, memory_bytes=204 << 20, packet_copies=2, turn_ms=500
        )
    with (
        pytest.raises(ValueError, match="limits"),
        raft.TransferPool(
            jobs=2, memory_bytes=128 << 20, packet_copies=2, turn_ms=500
        ),
    ):
        pytest.fail("The pool cannot send one legal image")

    with District(tmp_path / "north").voter("a") as a, slots() as pool:
        with pytest.raises(TypeError):
            copy.copy(pool)
        with (
            ThreadPoolExecutor(1) as worker,
            pytest.raises(RuntimeError, match="opening thread"),
        ):
            worker.submit(a.share_snapshot_transfers, pool).result()
        pool.close()
        with pytest.raises(RuntimeError, match="open transfer pool"):
            a.share_snapshot_transfers(pool)
