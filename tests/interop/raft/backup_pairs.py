"""Which result does a different application return after the site is lost?"""

import os
import shutil
import subprocess
import sys
from pathlib import Path

import pytest


def hosts(sdk: Path) -> dict[str, list[str]]:
    return {
        "C": ["./native/backup_c"],
        "C++": ["./native/backup_cpp"],
        "Java": [
            "java",
            "--enable-native-access=ALL-UNNAMED",
            f"-Djava.library.path={sdk}/lib",
            "-cp",
            f"{sdk}/quorumkit-all.jar:.",
            "BackupBook",
        ],
        "Python": [sys.executable, "-I", "-Werror", "backup_client.py"],
        "Rust": ["./target/debug/backup"],
    }


def run(command: list[str], mode: str, root: Path, data: bytes = b"") -> bytes:
    result = subprocess.run(
        [*command, mode, root],
        input=data,
        stdout=subprocess.PIPE,
        check=True,
        timeout=30,
    )
    return result.stdout


@pytest.mark.parametrize("writer", ["C", "C++", "Java", "Python", "Rust"])
def test_receipts(tmp_path: Path, writer: str) -> None:
    worker = os.environ.get("QUORUMKIT_ARCHIVE_WORKER")
    if worker is None:
        pytest.skip("Build the Java exchange with -Pbackup=true")
    commands = hosts(Path(os.environ["QUORUMKIT_NATIVE"]).parent.parent)
    for directory in ("queue", "site", "inventory"):
        (tmp_path / directory).mkdir(mode=0o700)
    run(commands[writer], "write", tmp_path)
    run([worker], "publish", tmp_path)

    # No recovery process can read the source or retry cache. Give the
    # application just the verified bytes, never any vote or voter disk.
    shutil.rmtree(tmp_path / "voter")
    shutil.rmtree(tmp_path / "queue")
    state = run([worker], "verify", tmp_path)
    assert state == bytes([2, 41, 7, 7, 42, 2, 9])
    for reader, program in commands.items():
        print("Archive:", writer, "->", reader, flush=True)
        assert run(program, "read", tmp_path, state) == b"7 -1 10\n"
