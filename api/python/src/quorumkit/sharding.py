"""Route unsigned 64-bit keys through a partition map or a partial cache."""

from __future__ import annotations

import ctypes
import sys
import weakref
from collections.abc import Iterable
from dataclasses import dataclass
from threading import Lock
from types import TracebackType
from typing import Self

from quorumkit import _sharding as native
from quorumkit._native import uint64

if sys.version_info >= (3, 12):
    from typing import override
else:
    from typing_extensions import override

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
class Route:
    """Target group, assignment epoch and Raft term on a request."""

    group: int
    generation: int
    term: int

    def __post_init__(self) -> None:
        uint64(self.group)
        uint64(self.generation)
        uint64(self.term)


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

    def at_term(self, term: int) -> Route:
        """Address a request to this group in the given term."""
        return Route(self.group, self.generation, term)

    def allows(
        self, key: int, request: Route, *, term: int, retired: bool
    ) -> bool:
        """Check the route at the receiver in the same step as the write."""
        if not isinstance(request, Route):
            raise TypeError("Expected a Route")
        if type(retired) is not bool:
            raise TypeError("Expected a boolean for retired")

        route = native.Route(request.group, request.generation, request.term)
        return bool(
            native.allows(
                self._native(), uint64(term), retired, uint64(key), route
            )
        )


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
        self._prepare()
        status = native.create(
            array, len(values), require_complete, self._handle
        )
        if status == native.NO_MEMORY:
            raise MemoryError("Could not allocate the ring")
        if status:
            raise ValueError("Overlapping rows or a gap in a complete map")

    @override
    def __getstate__(self) -> None:
        raise TypeError("A ring owns its native index and cannot be copied")

    def _prepare(self) -> None:
        if hasattr(self, "_handle"):
            raise RuntimeError("Use a new ring for another map")

        self._lock = Lock()
        self._handle = ctypes.c_void_p()

        # Register the output slot before C fills it. An interruption on
        # return still releases the new index. C accepts a null pointer.
        self._release = weakref.finalize(self, native.destroy, self._handle)

    def _open(self) -> ctypes.c_void_p:
        if not self._release.alive or not self._handle:
            raise RuntimeError("Ring is closed")
        return self._handle

    def reassign(self, expected: Row, group: int, generation: int) -> Ring:
        """Copy the index with a new owner and a later assignment epoch.

        A stale row or epoch raises ValueError. Commit the new map and
        fence the old writer before serving requests on the new assignment.
        """
        if not isinstance(expected, Row):
            raise TypeError("Expected a Row")

        result = Ring.__new__(Ring)
        result._prepare()
        with self._lock:
            status = native.reassign(
                self._open(),
                expected._native(),
                uint64(group),
                uint64(generation),
                result._handle,
            )
        return result._changed(status, "Stale assignment or epoch")

    def split(self, expected: Row, left: Row, right: Row) -> Ring:
        """Replace one assignment with two equal halves at later epochs.

        Commit the map and fence the old writer before serving either half.
        """
        return self._reshape(expected, left, right, merge=False)

    def merge(self, left: Row, right: Row, parent: Row) -> Ring:
        """Replace two equal halves with one row at a later epoch.

        Commit the map and fence both writers before serving the parent.
        """
        return self._reshape(left, right, parent, merge=True)

    def _reshape(self, a: Row, b: Row, c: Row, *, merge: bool) -> Ring:
        if not all(isinstance(row, Row) for row in (a, b, c)):
            raise TypeError("Expected three rows")

        change = native.merge_rows if merge else native.split_row
        result = Ring.__new__(Ring)
        result._prepare()
        with self._lock:
            status = change(
                self._open(),
                a._native(),
                b._native(),
                c._native(),
                result._handle,
            )

        return result._changed(status, "Stale assignment or invalid halves")

    def _changed(self, status: int, reason: str) -> Ring:
        if status == native.NO_MEMORY:
            raise MemoryError("Could not copy the ring")
        if status:
            raise ValueError(reason)

        return self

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
