"""Compare the installed simulators and run mixed groups from the unpacked SDK."""

import asyncio
import os
from pathlib import Path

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


def test_membership() -> None:
    sdk = Path(os.environ["QUORUMKIT_NATIVE"]).parent.parent
    asyncio.run(grow.rotations(sdk))
