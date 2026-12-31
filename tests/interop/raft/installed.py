"""Compare the installed simulators and run mixed groups from the unpacked SDK."""

import asyncio
import os
from pathlib import Path
from tempfile import TemporaryDirectory

import grow
import mixed
import pytest
from test_fee_replay import compare


@pytest.mark.parametrize("host", ["c", "cpp", "java", "rust"])
def test_fees(host: str) -> None:
    compare(Path(f"{host}.events").read_bytes())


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


def test_membership() -> None:
    sdk = Path(os.environ["QUORUMKIT_NATIVE"]).parent.parent
    asyncio.run(grow.rotations(sdk))
