"""Can a rejected restore publish a seed? Reopen with the archive offline."""

import os
import subprocess
from dataclasses import replace
from pathlib import Path

import pytest
from test_peer import LIVE

from quorumkit import raft

pytestmark = pytest.mark.skipif(not LIVE, reason="SDK has no live voter")
BOOK = bytes([2, 41, 7, 7, 42, 2, 9])


def request(root: Path, ticket: bytes) -> raft.SeedOptions:
    return raft.SeedOptions(
        workspace=root / "restore",
        owner="alice",
        generation=5,
        decision=ticket,
        group="fees-east",
        local="a",
        snapshot_format="receipts/1",
        workspace_bytes=256 << 20,
        reserve_bytes=1 << 20,
    )


def accept(_: raft.SeedCheck, book: bytes) -> bool:
    return book == BOOK


def test_seed_fields(tmp_path: Path) -> None:
    options = request(tmp_path, bytes(64))
    for bad in (bytes(63), bytes(65)):
        with pytest.raises(ValueError):
            raft.restore_seed(
                replace(options, decision=bad), raft.SeedMode.CREATE, accept
            )
    with pytest.raises(OverflowError):
        raft.restore_seed(
            replace(options, generation=1 << 64), raft.SeedMode.CREATE, accept
        )
    with pytest.raises((OSError, NotImplementedError)):
        raft.restore_seed(options, raft.SeedMode.CREATE, accept)
    assert not list(tmp_path.iterdir())


def test_seed_restart(tmp_path: Path) -> None:
    worker = os.environ.get("QUORUMKIT_SEED_FIXTURE")
    if worker is None:
        pytest.skip("No recovery worker in this build")
    subprocess.run([worker, "--prepare", str(tmp_path)], check=True)
    assert not (tmp_path / "site").exists()
    root = tmp_path / "restore"
    options = request(tmp_path, (tmp_path / "ticket").read_bytes())
    with pytest.raises(OSError):
        raft.restore_seed(
            replace(options, decision=bytes(64)), raft.SeedMode.CREATE, accept
        )
    with pytest.raises(raft.ApplicationError):
        raft.restore_seed(options, raft.SeedMode.CREATE, lambda *_: False)
    assert not (root / "import").exists()
    seen: list[tuple[raft.SeedCheck, bytes]] = []

    def interrupt(step: raft.SeedCheck, book: bytes) -> bool:
        seen.append((step, book))
        with pytest.raises(raft.BusyError):
            raft.restore_seed(options, raft.SeedMode.CREATE, accept)
        if step == raft.SeedCheck.REOPENED:
            raise KeyboardInterrupt
        return book == BOOK

    with pytest.raises(KeyboardInterrupt):
        raft.restore_seed(options, raft.SeedMode.CREATE, interrupt)
    assert seen == [
        (raft.SeedCheck.SOURCE, BOOK),
        (raft.SeedCheck.REOPENED, BOOK),
    ]
    assert (root / "building/quorumkit/image").is_file()
    assert not (root / "seed").exists()

    with pytest.raises(OSError):
        raft.restore_seed(options, raft.SeedMode.CREATE, accept)
    receipt = raft.restore_seed(options, raft.SeedMode.RESUME, accept)
    assert receipt.source == raft.CommitPosition(
        "fees", raft.LogPosition(8, 21)
    )
    assert receipt.target == raft.CommitPosition(
        "fees-east", raft.LogPosition(2, 1)
    )
    assert receipt == raft.restore_seed(options, raft.SeedMode.RESUME, accept)

    restored: list[raft.Entry] = []
    with raft.Peer(
        "fees-east",
        "a",
        root / "seed",
        apply=restored.append,
        prepare_restore=lambda entry: lambda: restored.append(entry),
        snapshot_format="receipts/1",
    ) as voter:
        assert voter.has_applied(receipt.target)
        assert [entry.data for entry in restored] == [BOOK]
