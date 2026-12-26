"""Ada times out. Should she start another write?

Another writer may already have changed the sign. Wait on the original
call to find out whether Ada got a receipt. See Lynch and Shvartsman,
section 4.1, for how concurrent writers choose fresh tags.
"""

from __future__ import annotations

from collections.abc import Callable
from dataclasses import dataclass
from typing import Generic, Literal, Self, TypeVar

from quorumkit._codec import Codec
from quorumkit._native import uint64
from quorumkit._simulation import Session, timeout
from quorumkit.abd import _native as native
from quorumkit.abd._rules import Request, Tag

T = TypeVar("T")


class BusyError(RuntimeError):
    """This door refused a second call. Wait for its first call to finish."""


class ReadTimeoutError(TimeoutError, Generic[T]):
    """Call pending.wait() to give the read more time."""

    def __init__(self, pending: Read[T]) -> None:
        super().__init__("The read is still waiting for replies")
        self.pending = pending


class WriteUnknownError(RuntimeError, Generic[T]):
    """The write can still take effect. Use pending.wait() to wait again."""

    def __init__(self, pending: Write[T]) -> None:
        super().__init__("The write may have reached a majority")
        self.pending = pending


@dataclass(frozen=True, slots=True)
class ReadResult(Generic[T]):
    """The pair chosen by the query. A server can already have a later tag."""

    request: Request
    tag: Tag
    value: T


@dataclass(frozen=True, slots=True)
class WriteReceipt:
    """A majority saved this tag or a later one."""

    request: Request
    tag: Tag


def _writer(writer: int | Literal["all"], peers: int) -> int:
    if not isinstance(writer, int):
        if type(writer) is str and writer == "all":
            return native.ALL_WRITERS
        raise TypeError('Choose a writer by number or use "all"')

    if uint64(writer) >= peers:
        raise ValueError("Choose a writer in the group")

    return writer


class Simulation(Session, Generic[T]):
    """Run one register on 1 to 64 doors with a virtual clock.

    Choose a writer by number or use writer="all". Each door keeps an
    in-memory disk until the with block ends. Use UTF8, BYTES, INT64 or
    a Codec that recovers each value from its bytes. Repeat the seed and
    calls to get the same packet delays. Use one thread for every call.
    """

    def __init__(
        self,
        *,
        initial: T,
        values: Codec[T],
        writer: int | Literal["all"],
        peers: int = 3,
        seed: int = 42,
    ) -> None:
        super().__init__(native.close)
        if not 1 <= uint64(peers) <= 64:
            raise ValueError("A register needs 1 to 64 peers")

        self._peers = peers
        self._writer = _writer(writer, peers)
        self._seed = uint64(seed)
        self._values = values
        self._initial = native.Bytes.of(values.encode(initial))

    def __enter__(self) -> Self:
        return self._open(
            native.open_group,
            self._peers,
            self._writer,
            self._initial,
            self._seed,
        )

    @property
    def doors(self) -> tuple[Door[T], ...]:
        """The doors in peer order, starting at zero. Each can serve reads."""
        return tuple(Door(self, peer) for peer in range(self._peers))

    def _run(self, call: Callable[..., int], *args: object) -> int:
        try:
            status = call(self._handle, *args)
        except BaseException:
            self._stop()
            raise

        if status == native.OK:
            return status
        if call is native.wait and status == native.INCOMPLETE:
            return status
        if status == native.BUSY:
            raise BusyError("Wait for the previous call at this door")
        if status == native.NOT_WRITER:
            raise PermissionError("Only the designated writer can write")
        if status == native.INVALID:
            raise ValueError("Check the door, power and call number")

        self._stop()
        if status == native.STOPPED:
            raise RuntimeError("ABD stopped. A write may have taken effect")
        raise RuntimeError(f"Unexpected ABD status {status}")

    def _wait(
        self, call: native.Call, ms: int, kind: int
    ) -> native.Result | None:
        answer = native.Result()
        status = self._run(native.wait, call, timeout(ms), answer)
        if status == native.INCOMPLETE:
            return None
        if answer.kind != kind:
            self._stop()
            raise RuntimeError("Wrong answer for this ABD call")

        return answer


@dataclass(frozen=True, slots=True)
class Door(Generic[T]):
    """One site and its disk. A restart brings this same door back online."""

    _shop: Simulation[T]
    number: int

    def read(self, *, timeout_ms: int = 10_000) -> T:
        """Read through a majority. A ReadTimeoutError carries the call."""
        return self.read_with_tag(timeout_ms=timeout_ms).value

    def read_with_tag(self, *, timeout_ms: int = 10_000) -> ReadResult[T]:
        """Return the value and tag that finished write-back together."""
        timeout(timeout_ms)
        return self.begin_read().wait(timeout_ms=timeout_ms)

    def write(self, value: T, *, timeout_ms: int = 10_000) -> WriteReceipt:
        """Wait for a receipt. A WriteUnknownError carries the admitted call."""
        timeout(timeout_ms)
        return self.begin_write(value).wait(timeout_ms=timeout_ms)

    def begin_read(self) -> Read[T]:
        """Start a read. Use wait() to get the name and its tag."""
        with self._shop._call():
            call = native.Call()
            self._shop._run(native.begin_read, uint64(self.number), call)
            return Read(self._shop, call)

    def begin_write(self, value: T) -> Write[T]:
        """Start one write. Use wait() to get its receipt."""
        with self._shop._call():
            data = native.Bytes.of(self._shop._values.encode(value))
            call = native.Call()
            self._shop._run(native.begin_write, uint64(self.number), data, call)
            return Write(self._shop, call)

    def crash(self) -> None:
        """Lose this door's call and answer. Its packets can still arrive."""
        with self._shop._call():
            self._shop._run(native.crash, uint64(self.number))

    def restart(self) -> None:
        """Reopen this door from its saved state."""
        with self._shop._call():
            self._shop._run(native.restart, uint64(self.number))


@dataclass(frozen=True, slots=True)
class Read(Generic[T]):
    """An admitted read. A new call at this door or a crash ends its life."""

    _shop: Simulation[T]
    _call: native.Call

    def wait(self, *, timeout_ms: int = 10_000) -> ReadResult[T]:
        """Run the group until write-back finishes or time runs out."""
        with self._shop._call():
            answer = self._shop._wait(self._call, timeout_ms, native.READ)
            if answer is None:
                raise ReadTimeoutError(self)

            request = self._call.request
            value = self._shop._values.decode(answer.value.copy())
            return ReadResult(
                Request(request.owner, request.sequence),
                Tag(answer.tag.counter, answer.tag.writer),
                value,
            )


@dataclass(frozen=True, slots=True)
class Write(Generic[T]):
    """An admitted write. A new call at this door or a crash ends its life."""

    _shop: Simulation[T]
    _call: native.Call

    def wait(self, *, timeout_ms: int = 10_000) -> WriteReceipt:
        """Wait for the original receipt without starting another write."""
        with self._shop._call():
            answer = self._shop._wait(self._call, timeout_ms, native.WRITTEN)
            if answer is None:
                raise WriteUnknownError(self)

            request = self._call.request
            return WriteReceipt(
                Request(request.owner, request.sequence),
                Tag(answer.tag.counter, answer.tag.writer),
            )
