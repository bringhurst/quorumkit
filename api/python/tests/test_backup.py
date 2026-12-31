"""Can the worker finish copying 7 after the voter saves 9 and closes?"""

import copy
import errno
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

import pytest
from test_peer import LIVE

from quorumkit import raft

pytestmark = pytest.mark.skipif(not LIVE, reason="SDK has no live voter")


def job(spool: Path, limit: int = 256 * 1024 * 1024) -> raft.Backup:
    return raft.Backup(
        spool,
        instance="registry-2026",
        job="morning",
        group="fees",
        snapshot_format="test-sum/1",
        minimum_index=2,
        queue_bytes=limit,
        reserve_bytes=64 * 1024 * 1024,
    )


@pytest.fixture
def spool(tmp_path: Path) -> Path:
    path = tmp_path / "queue"
    path.mkdir(mode=0o700)
    try:
        with job(path):
            pass
    except NotImplementedError:
        assert not list(path.iterdir())
        pytest.skip("SDK has no local backup queue")
    return path


def pin(path: Path, work: raft.Backup) -> bytes:
    now = 0
    total = 0

    def charge(entry: raft.Entry) -> None:
        nonlocal total
        total += int(entry.data)

    def restore(image: raft.Entry) -> None:
        nonlocal total
        total = int(image.data)

    with raft.Peer(
        "fees",
        "a",
        path,
        bootstrap=["a"],
        clock_ms=lambda: now,
        apply=charge,
        prepare_restore=lambda image: lambda: restore(image),
        snapshot_format="test-sum/1",
    ) as voter:
        now = voter.status.deadline_ms
        voter.tick()
        term = voter.status.term
        first = voter.propose(term, b"7")
        voter.snapshot(str(total).encode())
        saved = (path / "quorumkit/image").read_bytes()
        assert work.pin(voter) == first
        with pytest.raises(ValueError):
            work.pin(voter)
        with pytest.raises(RuntimeError, match="opening thread"):
            work.finish()

        voter.propose(term, b"2")
        voter.snapshot(str(total).encode())
        assert total == 9
        assert (path / "quorumkit/image").read_bytes() != saved
        return saved


def test_finish_after_close(spool: Path) -> None:
    with job(spool) as work, ThreadPoolExecutor(1) as voter:
        with pytest.raises(TypeError):
            copy.copy(work)
        with pytest.raises(raft.BusyError), job(spool):
            pytest.fail("The second job acquired the queue")
        first = voter.submit(pin, spool.parent / "voter", work).result()
        work.finish()
        with pytest.raises(ValueError):
            work.finish()

    assert (spool / "morning/image").read_bytes() == first
    assert (spool / "morning/ready").is_file()
    with pytest.raises(RuntimeError):
        work.finish()
    with pytest.raises(FileExistsError), job(spool):
        pytest.fail("An old job name was reused")


def test_no_cut_or_space(spool: Path) -> None:
    with pytest.raises(OSError) as failure, job(spool, limit=1):
        pytest.fail("The image cannot fit")
    assert failure.value.errno == errno.ENOSPC
    with (
        job(spool) as work,
        raft.Peer(
            "fees",
            "a",
            spool.parent / "voter",
            bootstrap=["a"],
            apply=lambda _: None,
            snapshot_format="test-sum/1",
            prepare_restore=lambda _: lambda: None,
        ) as voter,
    ):
        assert work.pin(voter) is None
        with pytest.raises(ValueError):
            work.finish()
    assert not list(spool.iterdir())
