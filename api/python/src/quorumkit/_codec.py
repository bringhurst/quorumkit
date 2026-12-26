"""How do all three doors give the same bytes the same meaning?"""

from collections.abc import Callable
from dataclasses import dataclass
from typing import Generic, TypeVar

T = TypeVar("T")


@dataclass(frozen=True, slots=True)
class Codec(Generic[T]):
    """Encode a value and recover it from the same bytes on every peer."""

    encode: Callable[[T], bytes]
    decode: Callable[[bytes], T]


def _encode_int(value: int) -> bytes:
    if type(value) is not int:
        raise TypeError("Expected an integer")

    return value.to_bytes(8, "big", signed=True)


def _decode_int(data: bytes) -> int:
    if len(data) != 8:
        raise ValueError("Expected eight bytes")

    return int.from_bytes(data, "big", signed=True)


def _bytes(data: bytes) -> bytes:
    return data


INT64 = Codec(_encode_int, _decode_int)
UTF8 = Codec[str](str.encode, bytes.decode)
BYTES = Codec(_bytes, _bytes)
