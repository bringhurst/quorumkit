"""Load the native SDK chosen by the host. Keep it open for the process."""

import ctypes
import os
import pathlib
import sys


def _path() -> pathlib.Path:
    path = pathlib.Path(os.environ.get("QUORUMKIT_NATIVE", ""))
    if not path.is_absolute():
        raise ImportError("Set QUORUMKIT_NATIVE to the absolute library path")

    return path


path = _path()
library = ctypes.CDLL(str(path))


def sibling(name: str) -> ctypes.CDLL:
    """Load another library from the SDK that owns the runtime."""
    suffix = "dylib" if sys.platform == "darwin" else "so"
    return ctypes.CDLL(str(path.with_name(f"libquorumkit_{name}.{suffix}")))


class Bytes(ctypes.Structure):
    """Keep the input alive through the call. Copy any borrowed output."""

    _fields_ = [
        ("data", ctypes.POINTER(ctypes.c_uint8)),
        ("size", ctypes.c_size_t),
    ]

    @classmethod
    def of(cls, data: bytes, limit: int) -> "Bytes":
        if type(data) is not bytes:
            raise TypeError("Encode the value as bytes")
        if len(data) > limit:
            raise ValueError(f"Expected at most {limit} bytes")

        buffer = (ctypes.c_uint8 * len(data)).from_buffer_copy(data)
        return cls(buffer, len(data))

    def copy(self) -> bytes:
        return ctypes.string_at(self.data, self.size)


def uint64(value: int) -> int:
    """Stop ctypes from wrapping a counter or turning True into peer one."""
    if type(value) is not int:
        raise TypeError("Expected an integer")
    if not 0 <= value < 1 << 64:
        raise OverflowError("Value does not fit in an unsigned 64-bit field")

    return value
