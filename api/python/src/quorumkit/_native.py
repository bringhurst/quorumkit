"""Load the native SDK chosen by the host. Keep it open for the process."""

import ctypes
import os
import pathlib


def _load() -> ctypes.CDLL:
    path = pathlib.Path(os.environ.get("QUORUMKIT_NATIVE", ""))
    if not path.is_absolute():
        raise ImportError("Set QUORUMKIT_NATIVE to the absolute library path")

    return ctypes.CDLL(str(path))


library = _load()


def uint64(value: int) -> int:
    """Stop ctypes from wrapping a counter or turning True into peer one."""
    if type(value) is not int:
        raise TypeError("Expected an integer")
    if not 0 <= value < 1 << 64:
        raise OverflowError("Value does not fit in an unsigned 64-bit field")

    return value
