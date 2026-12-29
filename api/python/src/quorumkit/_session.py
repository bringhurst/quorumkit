"""Who can close a session? The thread that opened it owns its native handle.

An application can call back into Python during a read. Keep the handle
alive until the caller has copied the answer.
"""

import ctypes
import sys
import threading
from collections.abc import Callable, Generator
from contextlib import contextmanager
from types import TracebackType

if sys.version_info >= (3, 12):
    from typing import override
else:
    from typing_extensions import override


class Session:
    """Keep a native handle on the thread that entered the with block."""

    def __init__(self, close: Callable[[ctypes.c_void_p], None]) -> None:
        if hasattr(self, "_handle"):
            raise RuntimeError("Use a new session to open another handle")

        self._entered = threading.Lock()
        self._owner: threading.Thread | None = None
        self._handle = ctypes.c_void_p()
        self._busy = False
        self._close = close

    @override
    def __getstate__(self) -> None:
        raise TypeError("A native handle has one owner and cannot be copied")

    @contextmanager
    def _opening(self) -> Generator[None, None, None]:
        # Only the first thread can enter, even if opening fails.
        if not self._entered.acquire(blocking=False):
            raise RuntimeError("Enter a session only once")

        self._owner = threading.current_thread()
        self._busy = True
        try:
            yield
        except BaseException:
            self._stop()
            raise
        finally:
            self._busy = False

    def __exit__(
        self,
        exc_type: type[BaseException] | None,
        exc: BaseException | None,
        traceback: TracebackType | None,
    ) -> None:
        self.close()

    def _check_owner(self) -> None:
        if threading.current_thread() is not self._owner:
            raise RuntimeError("Use the handle on the opening thread")
        if self._busy:
            raise RuntimeError("A call is already in progress")

    def _stop(self) -> None:
        if self._handle:
            handle = self._handle
            self._handle = ctypes.c_void_p()
            self._close(handle)

    def close(self) -> None:
        """Release the handle. Exiting the with block does this."""
        self._check_owner()
        self._stop()

    @contextmanager
    def _call(self) -> Generator[None, None, None]:
        self._check_owner()
        if not self._handle:
            raise RuntimeError("The session has stopped")

        self._busy = True
        try:
            yield
        finally:
            self._busy = False
