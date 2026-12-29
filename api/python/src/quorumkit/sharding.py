"""Route unsigned 64-bit keys through a partition map or a partial cache."""

from __future__ import annotations

import ctypes
import weakref
from collections.abc import Iterable
from dataclasses import dataclass
from threading import Lock
from types import TracebackType
from typing import Self

from quorumkit import _sharding as native
from quorumkit._native import uint64

_SIZE = 1 << 64


@dataclass(frozen=True, slots=True)
class Range:
    """Walk from start up to stop. Equal endpoints cover the whole ring."""

    start: int
    stop: int

    def __post_init__(self) -> None:
        uint64(self.start)
        uint64(self.stop)

    def _native(self) -> native.Range:
        return native.Range(self.start, self.stop)

    def __contains__(self, key: int) -> bool:
        return bool(native.contains(self._native(), uint64(key)))

    @property
    def width(self) -> int:
        """Number of keys, from 1 through 2**64."""
        count = native.width(self._native())
        return _SIZE if count.full else int(count.low)

    def overlaps(self, other: Range) -> bool:
        """Do these ranges share a key?"""
        return bool(native.overlaps(self._native(), other._native()))

    def within(self, outer: Range) -> bool:
        """Does outer cover every key in this range?"""
        return bool(native.within(self._native(), outer._native()))

    def split(self, cut: int) -> tuple[Range, Range]:
        """Give the cut to the second child. Both children need keys."""
        parts = (native.Range * 2)()
        if not native.split(self._native(), uint64(cut), parts):
            raise ValueError("Choose a cut inside the range after its start")

        return _range(parts[0]), _range(parts[1])

    def join(self, other: Range) -> Range:
        """Join disjoint neighbors in clockwise order."""
        result = native.Range()
        if not native.join(self._native(), other._native(), result):
            raise ValueError("Expected consecutive disjoint ranges")

        return _range(result)

    @staticmethod
    def partition(count: int, index: int) -> Range:
        """Pick one of 1 to 2**64 rows by its zero-based index.

        Start at zero. Give any spare keys to the first rows.
        """
        if type(count) is not int:
            raise TypeError("Expected an integer count")
        if not 1 <= count <= _SIZE:
            raise ValueError("Expected 1 to 2**64 rows")

        # A full partition has one row per key. Only the count needs bit 65.
        size = (
            native.Count(0, True)
            if count == _SIZE
            else native.Count(count, False)
        )
        result = native.Range()
        status = native.partition(size, uint64(index), result)
        if status == native.INVALID:
            raise IndexError("Partition index out of range")
        if status:
            raise RuntimeError("Could not start the Lean runtime")

        return _range(result)


@dataclass(frozen=True, slots=True)
class Row:
    """The owner of a range at one assignment generation."""

    range: Range
    group: int
    generation: int

    def __post_init__(self) -> None:
        if not isinstance(self.range, Range):
            raise TypeError("Expected a Range")

        uint64(self.group)
        uint64(self.generation)

    def _native(self) -> native.Row:
        return native.Row(self.range._native(), self.group, self.generation)


def _range(value: native.Range) -> Range:
    return Range(value.start, value.stop)


def _row(value: native.Row) -> Row:
    return Row(_range(value.range), value.group, value.generation)


class Ring:
    """Copy disjoint rows into an immutable index.

    Use ``with Ring(rows) as ring`` for a complete map. Pass
    ``require_complete=False`` for a cache that can have gaps. Overlap
    or a missing owner in a complete map raises ValueError. Close the
    index after use. Each result stays valid after close.
    """

    def __init__(
        self, rows: Iterable[Row], *, require_complete: bool = True
    ) -> None:
        if type(require_complete) is not bool:
            raise TypeError("Expected a boolean for require_complete")

        values = [row._native() for row in rows]
        array = (native.Row * len(values))(*values)
        self._lock = Lock()
        self._handle = ctypes.c_void_p()
        status = native.create(
            array, len(values), require_complete, self._handle
        )
        if status == native.NO_MEMORY:
            raise MemoryError("Could not allocate the ring")
        if status:
            raise ValueError("Overlapping rows or a gap in a complete map")

        self._release = weakref.finalize(self, native.destroy, self._handle)

    def _open(self) -> ctypes.c_void_p:
        if not self._release.alive:
            raise RuntimeError("Ring is closed")
        return self._handle

    def lookup(self, key: int) -> Row | None:
        """Return the owner, or None for a gap in the cache."""
        # ctypes releases the GIL. Keep close out until the copy is done.
        with self._lock:
            hit = native.lookup(self._open(), uint64(key))
            return _row(hit.contents) if hit else None

    def overlaps(self, query: Range) -> list[Row]:
        """Return each hit once in order of exclusive end."""
        span = query._native()
        with self._lock:
            handle = self._open()
            count = native.query(handle, span, None, 0)
            hits = (native.Row * count)()
            native.query(handle, span, hits, count)

        return [_row(hit) for hit in hits]

    def close(self) -> None:
        """Release the index. Repeated calls have no effect."""
        with self._lock:
            self._release()

    def __enter__(self) -> Self:
        with self._lock:
            self._open()
        return self

    def __exit__(
        self,
        exc_type: type[BaseException] | None,
        exc: BaseException | None,
        traceback: TracebackType | None,
    ) -> None:
        self.close()
