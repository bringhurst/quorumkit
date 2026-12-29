"""B answers Gale. C answers Steve. Which name should Bob copy?

Group.select returns the peer whose tag and bytes to copy. Give the server
replies to Group.acknowledged before Bob takes the name home. See Attiya,
Bar-Noy and Dolev, Sharing Memory Robustly, section 4.
"""

import ctypes
import dataclasses
import itertools
from collections.abc import Iterable

from quorumkit import _native


@dataclasses.dataclass(frozen=True, slots=True)
class Tag:
    """Identity of one value. Keep the same bytes with a tag."""

    counter: int
    writer: int


INITIAL = Tag(0, 0)


@dataclasses.dataclass(frozen=True, slots=True)
class Request:
    """Save a fresh positive sequence for this owner before sending."""

    owner: int
    sequence: int


@dataclasses.dataclass(frozen=True, slots=True)
class Report:
    """One query reply. Keep the value bytes with the authenticated peer."""

    peer: int
    request: Request
    tag: Tag


@dataclasses.dataclass(frozen=True, slots=True)
class Ack:
    """One server's reply after saving the requested tag or a later one."""

    peer: int
    request: Request
    requested: Tag
    saved: Tag


class ConflictError(ValueError):
    """Two different values have the same tag."""


# Match quorumkit/abd.h. Keep the C buffers private to each call.
class _Group(ctypes.Structure):
    _fields_ = [
        ("size", ctypes.c_uint64),
        ("query_count", ctypes.c_uint64),
        ("propagation_count", ctypes.c_uint64),
    ]


class _Tag(ctypes.Structure):
    _fields_ = [("counter", ctypes.c_uint64), ("writer", ctypes.c_uint64)]


class _Request(ctypes.Structure):
    _fields_ = [("owner", ctypes.c_uint64), ("sequence", ctypes.c_uint64)]


class _Report(ctypes.Structure):
    _fields_ = [("peer", ctypes.c_uint64), ("request", _Request), ("tag", _Tag)]


class _Ack(ctypes.Structure):
    _fields_ = [
        ("peer", ctypes.c_uint64),
        ("request", _Request),
        ("requested", _Tag),
        ("saved", _Tag),
    ]


_valid = _native.library.quorumkit_abd_valid
_valid.argtypes = [_Group]
_valid.restype = ctypes.c_bool

_successor = _native.library.quorumkit_abd_successor
_successor.argtypes = [
    _Group,
    ctypes.c_uint64,
    ctypes.c_uint64,
    _Tag,
    ctypes.POINTER(_Tag),
]
_successor.restype = ctypes.c_int

_install = _native.library.quorumkit_abd_install
_install.argtypes = [
    _Group,
    _Tag,
    _Tag,
    ctypes.c_bool,
    ctypes.POINTER(ctypes.c_bool),
]
_install.restype = ctypes.c_int

_select = _native.library.quorumkit_abd_select
_select.argtypes = [
    _Group,
    _Request,
    ctypes.POINTER(_Report),
    ctypes.c_size_t,
    ctypes.POINTER(ctypes.c_uint64),
]
_select.restype = ctypes.c_int

_acknowledged = _native.library.quorumkit_abd_acknowledged
_acknowledged.argtypes = [
    _Group,
    _Request,
    _Tag,
    ctypes.POINTER(_Ack),
    ctypes.c_size_t,
]
_acknowledged.restype = ctypes.c_int

_INCOMPLETE = 2


def _check(status: int) -> None:
    if status == 1:
        raise ValueError("Invalid ABD input")
    if status == 3:
        raise OverflowError("ABD writer counter exhausted")
    if status == 4:
        raise ConflictError("Two values for one ABD tag")
    if status != 0:
        raise RuntimeError(f"Unexpected ABD status {status}")


def _tag(tag: Tag) -> _Tag:
    return _Tag(_native.uint64(tag.counter), _native.uint64(tag.writer))


def _request(request: Request) -> _Request:
    return _Request(
        _native.uint64(request.owner), _native.uint64(request.sequence)
    )


class Group:
    """A fixed group of 1 to 64 servers numbered from zero."""

    def __init__(
        self, size: int, query_count: int, propagation_count: int
    ) -> None:
        self._group = _Group(
            _native.uint64(size),
            _native.uint64(query_count),
            _native.uint64(propagation_count),
        )
        if not _valid(self._group):
            raise ValueError("Invalid ABD group")

    def successor(self, writer: int, reserved: int, observed: Tag) -> Tag:
        """Choose the next tag. A sole writer can pass INITIAL for observed.

        Authorize the writer first. Save the new counter before sending.
        """
        next_tag = _Tag()
        status = _successor(
            self._group,
            _native.uint64(writer),
            _native.uint64(reserved),
            _tag(observed),
            ctypes.byref(next_tag),
        )
        _check(status)

        return Tag(next_tag.counter, next_tag.writer)

    def should_replace(
        self, stored: Tag, incoming: Tag, same_value: bool
    ) -> bool:
        """Should the server save the incoming tag and bytes?

        Compare the exact bytes for same_value. Save before replying.
        """
        if not isinstance(same_value, bool):
            raise TypeError("Expected a boolean byte comparison")

        replace = ctypes.c_bool()
        status = _install(
            self._group,
            _tag(stored),
            _tag(incoming),
            same_value,
            ctypes.byref(replace),
        )
        _check(status)

        return replace.value

    def select(self, request: Request, reports: Iterable[Report]) -> int | None:
        """Return the peer to copy or None while waiting for more replies.

        Authenticate each sender. Check that equal tags have identical bytes.
        """
        # One extra row lets the C API reject an oversized batch even if the
        # caller passed a never-ending iterator.
        rows = [
            _Report(_native.uint64(r.peer), _request(r.request), _tag(r.tag))
            for r in itertools.islice(reports, self._group.size + 1)
        ]

        source = ctypes.c_uint64()
        status = _select(
            self._group,
            _request(request),
            (_Report * len(rows))(*rows),
            len(rows),
            ctypes.byref(source),
        )
        if status == _INCOMPLETE:
            return None

        _check(status)
        return source.value

    def acknowledged(
        self, request: Request, requested: Tag, replies: Iterable[Ack]
    ) -> bool:
        """Have enough servers saved the requested tag or a later one?"""
        rows = [
            _Ack(
                _native.uint64(a.peer),
                _request(a.request),
                _tag(a.requested),
                _tag(a.saved),
            )
            for a in itertools.islice(replies, self._group.size + 1)
        ]

        status = _acknowledged(
            self._group,
            _request(request),
            _tag(requested),
            (_Ack * len(rows))(*rows),
            len(rows),
        )
        if status == _INCOMPLETE:
            return False

        _check(status)
        return True
