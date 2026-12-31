"""Compare the installed simulators and run mixed groups from the unpacked SDK."""

import asyncio
import os
import subprocess
from pathlib import Path
from tempfile import TemporaryDirectory

import grow
import mixed
import pytest
from test_fee_replay import compare

from quorumkit import raft


@pytest.mark.parametrize("host", ["c", "cpp", "java", "rust"])
def test_fees(host: str) -> None:
    compare(Path(f"{host}.events").read_bytes())


def test_inspect_closed_voter(tmp_path: Path) -> None:
    sdk = Path(os.environ["QUORUMKIT_NATIVE"]).parent.parent
    tool = sdk / "bin/quorumkit-inspect-raft"
    disk = tmp_path / "office"
    now = 0
    applied: list[raft.Entry] = []

    def inspect(*args: str) -> subprocess.CompletedProcess[str]:
        before = grow.files(disk)
        report = subprocess.run(
            [tool, disk, "fees", "a", "book/1", *args],
            capture_output=True,
            text=True,
            timeout=10,
            check=False,
        )
        assert grow.files(disk) == before
        return report

    with raft.Peer(
        "fees",
        "a",
        disk,
        bootstrap=["a"],
        apply=applied.append,
        snapshot_format="book/1",
        prepare_restore=lambda image: lambda: applied.append(image),
        clock_ms=lambda: now,
    ) as a:
        now = a.status.deadline_ms
        a.tick()
        a.propose(a.status.term, b"7")
        a.snapshot(b"paid:41:7")
        busy = inspect()
        assert busy.returncode == 3 and "reason=busy" in busy.stdout
        # The rejected inspector must leave A able to save the suffix.
        assert a.propose(a.status.term, b"2").index == 3

    closed = inspect()
    assert closed.returncode == 0
    assert "snapshot_index=2 state_bytes=9" in closed.stdout
    assert "first=3 last=3 live_bytes=25" in closed.stdout
    assert "last_receipt=unknown" in closed.stdout
    assert "paid:41" not in closed.stdout

    checker = tmp_path / "read fee"
    checker.write_text(
        "#!/usr/bin/env python3\n"
        "# Verify the saved payment before looking for the suffix.\n"
        "import sys\n"
        "fields = 'check-raft-v1 fees book/1 2 2 1 a 0'.split()\n"
        "if sys.argv[1:] != fields or sys.stdin.buffer.read(10) != b'paid:41:7':\n"
        "    sys.exit(1)\n"
    )
    checker.chmod(0o700)
    verified = inspect("verify", str(checker))
    assert (
        verified.returncode == 0 and "application=accepted" in verified.stdout
    )
    assert "paid:41" not in verified.stdout + verified.stderr

    plan = ("plan-recovery", str(checker), "fees", "2")
    covered = inspect(*plan, "3")
    assert covered.returncode == 0
    assert "required_first=3 required_last=3" in covered.stdout
    assert "receipt_position=suffix commit=unverified" in covered.stdout
    missing = inspect(*plan, "4")
    assert missing.returncode == 2 and "missing-suffix" in missing.stdout


def test_trios() -> None:
    sdk = Path(os.environ["QUORUMKIT_NATIVE"]).parent.parent
    consumer = Path(os.environ["QUORUMKIT_CONSUMER"])
    asyncio.run(mixed.trios(sdk, consumer))


HOSTS = ("C", "C++", "Java", "Python", "Rust")


@pytest.mark.parametrize("writer", HOSTS)
@pytest.mark.parametrize("reader", HOSTS)
def test_transfer(tmp_path: Path, writer: str, reader: str) -> None:
    sdk = Path(os.environ["QUORUMKIT_NATIVE"]).parent.parent
    commands = grow.programs(sdk)
    print("Transfer:", writer, "->", reader, flush=True)
    # Release both full-size images before starting the next pair.
    with TemporaryDirectory(dir=tmp_path) as directory:
        asyncio.run(
            grow.transfer(Path(directory), commands[writer], commands[reader])
        )


@pytest.mark.parametrize("host", HOSTS)
def test_recovery(tmp_path: Path, host: str) -> None:
    worker = os.environ.get("QUORUMKIT_SEED_FIXTURE")
    if worker is None:
        pytest.skip("Build the recovery worker with -Pbackup=true")
    sdk = Path(os.environ["QUORUMKIT_NATIVE"]).parent.parent
    grow.recover(sdk, tmp_path, worker, host)


def test_membership() -> None:
    sdk = Path(os.environ["QUORUMKIT_NATIVE"]).parent.parent
    asyncio.run(grow.rotations(sdk))
