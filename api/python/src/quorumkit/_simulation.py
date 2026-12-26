"""Who can close a shop? The thread that opened it owns its native handle.

An application can call back into Python during a read. Keep the handle
alive until the caller has copied the answer.
"""

import ctypes
import sys
import threading
from collections.abc import Callable, Iterator
from contextlib import contextmanager
from types import TracebackType
from typing import Self

from quorumkit._native import path, uint64


def library(protocol: str) -> ctypes.CDLL:
    suffix = "dylib" if sys.platform == "darwin" else "so"
    name = f"libquorumkit_{protocol}_simulation.{suffix}"
    return ctypes.CDLL(str(path.with_name(name)))


def timeout(ms: int) -> int:
    if not 1 <= uint64(ms) <= 60_000:
        raise ValueError("Wait for 1 to 60,000 virtual milliseconds")

    return ms


class Session:
    """Keep one simulation on its opening thread until the with block ends."""

    def __init__(self, close: Callable[[ctypes.c_void_p], None]) -> None:
        self._owner: threading.Thread | None = None
        self._handle = ctypes.c_void_p()
        self._busy = False
        self._close = close

    def __getstate__(self) -> None:
        raise TypeError("A simulation has one owner and cannot be copied")

    def _open(self, start: Callable[..., int], *args: object) -> Self:
        if self._owner is not None:
            raise RuntimeError("Enter a simulation only once")

        self._owner = threading.current_thread()
        self._busy = True
        try:
            if start(*args, self._handle) != 0:
                raise RuntimeError("Could not start the simulation")
        except BaseException:
            self._stop()
            raise
        finally:
            self._busy = False

        return self

    def __exit__(
        self,
        exc_type: type[BaseException] | None,
        exc: BaseException | None,
        traceback: TracebackType | None,
    ) -> None:
        self.close()

    def _check_owner(self) -> None:
        if threading.current_thread() is not self._owner:
            raise RuntimeError("Use the simulation on the opening thread")
        if self._busy:
            raise RuntimeError("A simulation call is already in progress")

    def _stop(self) -> None:
        if self._handle:
            handle = self._handle
            self._handle = ctypes.c_void_p()
            self._close(handle)

    def close(self) -> None:
        """Discard the group and disks. Exiting the with block does this."""
        self._check_owner()
        self._stop()

    @contextmanager
    def _call(self) -> Iterator[None]:
        self._check_owner()
        if not self._handle:
            raise RuntimeError("The simulation has stopped")

        self._busy = True
        try:
            yield
        finally:
            self._busy = False
