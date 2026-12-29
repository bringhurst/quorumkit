"""May Bob send a query before saving its number?

A restart could give that number to another read. Save each new image
before taking any packets or replies from the C register. See the proof
in QuorumKit.ABD.History.Native and the two trips in ABD, section 4.
"""

from __future__ import annotations

import sys
import threading
from abc import ABC, abstractmethod
from collections.abc import Callable
from dataclasses import dataclass
from enum import Enum
from typing import Literal, Self

from quorumkit._native import Bytes, uint64
from quorumkit._session import Session
from quorumkit.abd import _native, _peer
from quorumkit.abd._calls import BusyError, ReadResult, WriteReceipt, writer_id
from quorumkit.abd._rules import Request, Tag, _check

if sys.version_info >= (3, 12):
    from typing import override
else:
    from typing_extensions import override


@dataclass(frozen=True, slots=True)
class Image:
    """One complete disk image. Publish both fields together."""

    generation: int
    data: bytes


class SaveError(OSError):
    """The peer stopped. The save may have succeeded. Check __cause__."""


class Store(ABC):
    """Storage for one peer. Exclude other owners and guard against rollback.

    Call super().__init__() to set up the lock on this object. The host
    must also keep other processes and objects off the same disk.
    """

    def __init__(self) -> None:
        self._lease = threading.Lock()

    @abstractmethod
    def load(self) -> Image | None:
        """Return the latest complete image, or None for an empty store."""

    @abstractmethod
    def save(self, image: Image) -> None:
        """Replace the image atomically on stable storage or raise."""


class MemoryStore(Store):
    """A test disk that lasts as long as this object."""

    def __init__(self) -> None:
        super().__init__()
        self._image: Image | None = None

    @override
    def load(self) -> Image | None:
        return self._image

    @override
    def save(self, image: Image) -> None:
        current = self._image.generation if self._image else 0
        if image.generation != current + 1:
            raise OSError("Unexpected register generation")

        self._image = image


@dataclass(frozen=True, slots=True, kw_only=True)
class Options:
    """One majority group. Choose a writer by number or use writer="all".

    All peers agree on the name, initial bytes, writer and encoding.
    Give each new group a fresh name. Names and encodings take 1 to 255
    bytes. Each value takes up to 65,536 bytes.
    """

    name: bytes
    peers: int
    writer: int | Literal["all"]
    initial: bytes
    encoding: bytes = b"bytes"

    def create(self, peer: int, store: Store) -> Register:
        """Enter the with block to create a new peer on an empty store."""
        return Register(self, peer, store, create=True)

    def reopen(self, peer: int, store: Store) -> Register:
        """Enter the with block to reopen the latest complete image."""
        return Register(self, peer, store, create=False)


class Phase(Enum):
    """Which replies does this caller still need?"""

    IDLE = 0
    QUERY = 1
    COPY = 2


@dataclass(frozen=True, slots=True)
class Status:
    """Local progress. Another peer may already have a newer tag."""

    local: Tag
    phase: Phase
    pending: Request | None


@dataclass(frozen=True, slots=True)
class Packet:
    """Send these bytes to one peer over an authenticated connection."""

    to: int
    data: bytes


@dataclass(frozen=True, slots=True)
class Step:
    """One event. A one-peer call can start and finish in the same step."""

    started: Request | None
    outgoing: tuple[Packet, ...]
    completed: ReadResult[bytes] | WriteReceipt | None


def _step(peer: int, reply: _peer.Step) -> Step:
    started = Request(peer, reply.started) if reply.started else None
    completed: ReadResult[bytes] | WriteReceipt | None = None
    if reply.result:
        request = Request(peer, reply.completed)
        tag = Tag(reply.tag.counter, reply.tag.writer)
        if reply.result == _native.READ:
            completed = ReadResult(request, tag, reply.value.copy())
        elif reply.result == _native.WRITTEN:
            completed = WriteReceipt(request, tag)
        else:
            raise RuntimeError("Unknown register result")

    # Every destination gets the same immutable bytes.
    mask = reply.destinations
    data = reply.packet.copy()
    packets = tuple(
        Packet(p, data) for p in range(mask.bit_length()) if mask >> p & 1
    )
    return Step(started, packets, completed)


class Register(Session):
    """Use Options.create or Options.reopen in a with block on one thread.

    Keep serving other peers while a call waits. Close and reopen after
    a failed save. An interrupted write may still take effect.
    """

    def __init__(
        self, options: Options, peer: int, store: Store, *, create: bool
    ) -> None:
        super().__init__(_peer.close)
        self._peer = uint64(peer)
        self._store = store
        self._leased = False
        self._create = create
        self._group = _peer.Options(
            Bytes.of(options.name, 255),
            self._peer,
            uint64(options.peers),
            writer_id(options.writer, options.peers),
            Bytes.of(options.initial, _native.MAX_VALUE),
            Bytes.of(options.encoding, 255),
        )

    def __enter__(self) -> Self:
        with self._opening():
            if not self._store._lease.acquire(blocking=False):
                raise RuntimeError("Register store already open")

            self._leased = True
            saved = self._store.load()
            save = _peer.Image()
            if self._create:
                if saved is not None:
                    raise FileExistsError("Register store already exists")

                result = _peer.create(self._group, self._handle, save)
            else:
                if saved is None:
                    raise FileNotFoundError("Missing register image")

                image = _peer.Image(
                    uint64(saved.generation),
                    Bytes.of(saved.data, _peer.MAX_RECORD),
                )
                result = _peer.reopen(self._group, image, self._handle, save)

            if result == _peer.BAD_IMAGE:
                raise OSError("Invalid register image")
            if result == _peer.UNAVAILABLE:
                raise RuntimeError("Cannot start the native register")

            _check(result)
            self._publish(save)

        return self

    @override
    def _stop(self) -> None:
        super()._stop()
        if self._leased:
            self._leased = False
            self._store._lease.release()

    @property
    def status(self) -> Status:
        """Return the local tag and any pending call."""
        with self._call():
            return self._status

    def _publish(self, save: _peer.Image) -> Step:
        if save.generation:
            image = Image(save.generation, save.bytes.copy())
            try:
                self._store.save(image)
            except Exception as error:
                # A store can raise PermissionError after saving. Only
                # the peer can refuse a write before it starts.
                raise SaveError(
                    "Reopen the register to check the save"
                ) from error

        reply = _peer.Step()
        _check(_peer.release(self._handle, reply))
        local = Tag(reply.local.counter, reply.local.writer)
        pending = Request(self._peer, reply.pending) if reply.pending else None
        self._status = Status(local, Phase(reply.phase), pending)
        return _step(self._peer, reply)

    def _event(self, call: Callable[..., int], *args: object) -> Step:
        with self._call():
            try:
                save = _peer.Image()
                result = call(self._handle, *args, save)
                if result == _native.OK:
                    return self._publish(save)
                if result == _peer.LOST_RESERVATION:
                    raise OSError("Register lost a writer reservation")
                if result not in (
                    _native.INVALID,
                    _native.BUSY,
                    _native.NOT_WRITER,
                ):
                    _check(result)
            except BaseException:
                self._stop()
                raise

            if result == _native.BUSY:
                raise BusyError("A register call is already pending")
            if result == _native.NOT_WRITER:
                raise PermissionError("Only the designated writer can write")
            raise ValueError("Invalid ABD input")

    def begin_read(self) -> Step:
        """Save a new request number and ask for the current sign."""
        return self._event(_peer.begin_read)

    def begin_write(self, value: bytes) -> Step:
        """Start a new write of up to 65,536 bytes."""
        return self._event(
            _peer.begin_write, Bytes.of(value, _native.MAX_VALUE)
        )

    def receive(self, sender: int, packet: bytes) -> Step:
        """Deliver a complete packet from an authenticated sender."""
        data = Bytes.of(packet, _peer.MAX_RECORD)
        return self._event(_peer.receive, uint64(sender), data)

    def retry(self) -> Step:
        """Send the same request again to peers that have yet to reply."""
        return self._event(_peer.retry)
