"""Compare committed log records from two readers without starting a peer."""

import ctypes
from dataclasses import dataclass

from quorumkit import _history as native
from quorumkit._native import uint64


@dataclass(frozen=True, slots=True)
class Reading:
    """One reader's committed records starting at offset ``base``.

    Offsets count records from zero in one log. After compaction, pass
    the reader's trusted prefix ``[0, base)`` as ``prior`` if available.
    Each record can contain any bytes, including no bytes.
    """

    log: int
    reader: int
    records: tuple[bytes, ...]
    base: int = 0
    prior: tuple[bytes, ...] = ()

    def __post_init__(self) -> None:
        uint64(self.log)
        uint64(self.reader)
        uint64(self.base)

        for part in (self.prior, self.records):
            if type(part) is not tuple or any(
                type(r) is not bytes for r in part
            ):
                raise TypeError("Expected a tuple of byte strings")

    def _native(self) -> native.Reading:
        return native.Reading(
            self.log,
            self.reader,
            self.base,
            native.Records.of(self.prior),
            native.Records.of(self.records),
        )

    def _at(self, offset: int) -> bytes:
        if offset < self.base:
            return self.prior[offset]
        return self.records[offset - self.base]


@dataclass(frozen=True, slots=True)
class Agreement:
    """Number of matching records from offset zero."""

    length: int


@dataclass(frozen=True, slots=True)
class Conflict:
    """First differing offset, both reader IDs and their record bytes."""

    offset: int
    first: int
    second: int
    left: bytes
    right: bytes


@dataclass(frozen=True, slots=True)
class MissingPrefix:
    """The reader needs a trusted prefix from zero through length - 1."""

    reader: int
    length: int


def check_log(
    left: Reading, right: Reading
) -> Agreement | Conflict | MissingPrefix:
    """Compare records in a single log. Agreement says nothing about freshness."""
    offset = ctypes.c_uint64()
    status = native.check_log(left._native(), right._native(), offset)
    value = offset.value

    if status == 0:
        return Agreement(value)
    if status == 1:
        return Conflict(
            value, left.reader, right.reader, left._at(value), right._at(value)
        )
    if status in (2, 3):
        return MissingPrefix(
            left.reader if status == 2 else right.reader, value
        )
    if status == 4:
        raise ValueError("Expected two readings of the same log")
    raise RuntimeError("Could not start the Lean runtime")
