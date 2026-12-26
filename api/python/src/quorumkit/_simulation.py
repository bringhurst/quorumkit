"""Where does the clock run? Each simulator owns one virtual clock."""

from collections.abc import Callable
from typing import Self

from quorumkit._native import uint64
from quorumkit._session import Session


def timeout(ms: int) -> int:
    if not 1 <= uint64(ms) <= 60_000:
        raise ValueError("Wait for 1 to 60,000 virtual milliseconds")

    return ms


class SimulationSession(Session):
    """Keep the group and its disks until the with block ends."""

    def _open(self, start: Callable[..., int], *args: object) -> Self:
        with self._opening():
            if start(*args, self._handle) != 0:
                raise RuntimeError("Could not start the simulation")

        return self
