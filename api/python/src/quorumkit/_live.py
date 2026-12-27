"""When can B change the sign? Apply each committed entry before replying.

One Peer runs the native Raft driver on the host's thread. Connect it to
TLS or use your own authenticated transport. See Raft §5.3 and §7 for log
replication and snapshots.
"""

from __future__ import annotations

import ctypes
import os
import time
from collections.abc import Callable, Sequence
from dataclasses import dataclass, field
from typing import Self

from quorumkit import _raft_peer as native
from quorumkit._native import Bytes, uint64
from quorumkit._session import Session


class NotLeaderError(RuntimeError):
    """This voter refused the call. Ask the shop for its current leader."""


class ApplicationError(RuntimeError):
    """An application callback failed. The local driver has stopped."""


@dataclass(frozen=True, slots=True)
class LogPosition:
    """Where the leader put an order. It may still lose this entry."""

    term: int
    index: int


@dataclass(frozen=True, slots=True)
class Entry:
    """A committed command or a snapshot through this position."""

    position: LogPosition
    data: bytes


@dataclass(frozen=True, slots=True)
class Request:
    """Send data to this destination. Keep the request to match the reply."""

    destination: str
    data: bytes
    number: int
    _instance: int = field(repr=False)


@dataclass(frozen=True, slots=True)
class Status:
    """Local Raft progress and the next deadline on the host clock."""

    term: int
    committed: int
    applied: int
    deadline_ms: int
    leader_ready: bool


def _name(value: str) -> bytes:
    if type(value) is not str:
        raise TypeError("Use a string for a group or voter name")

    name = value.encode()
    if not 1 <= len(name) <= 256 or b"\0" in name:
        raise ValueError("Use 1 to 256 UTF-8 bytes without a zero byte")
    return name


def _now() -> int:
    return time.monotonic_ns() // 1_000_000


class Peer(Session):
    """Drive one durable voter in a with block on one thread.

    Pass bootstrap only for a new directory. Omit it to recover. Start
    the application from its initial state before opening. Apply entries
    in order and restore snapshots through their last included position.
    Replay can call both functions. Keep external effects out of them.

    Call connect once and step in a loop to use TLS. For a custom
    transport, take requests after opening and after every call. Complete
    each one with a reply or a timeout. Tick by status.deadline_ms on
    the same monotonic clock. The default clock uses time.monotonic_ns().
    """

    def __init__(
        self,
        group: str,
        local: str,
        directory: str | os.PathLike[str],
        *,
        apply: Callable[[Entry], None],
        restore: Callable[[Entry], None] | None = None,
        bootstrap: Sequence[str] | None = None,
        clock_ms: Callable[[], int] = _now,
    ) -> None:
        lib = native.library()
        super().__init__(lib.quorumkit_raft_peer_close)
        self._lib = lib
        self._group = _name(group)
        self._local = _name(local)
        self._directory = os.fsencode(directory)
        if not self._directory or b"\0" in self._directory:
            raise ValueError("Invalid voter directory")

        self._voters = None
        if bootstrap is not None:
            if isinstance(bootstrap, str) or not 1 <= len(bootstrap) <= 512:
                raise ValueError("Pass a list of 1 to 512 voters")

            self._voters = tuple(_name(voter) for voter in bootstrap)

        self._apply = apply
        self._restore = restore
        self._clock = clock_ms
        self._outgoing: list[Request] = []

    def __enter__(self) -> Self:
        with self._opening():
            args = (self._group, self._local, self._directory)
            now = uint64(self._clock())
            if self._voters is None:
                status = self._lib.quorumkit_raft_peer_reopen(
                    *args, now, self._handle
                )
            else:
                count = len(self._voters)
                names = (ctypes.c_char_p * count)(*self._voters)
                status = self._lib.quorumkit_raft_peer_create(
                    *args, names, count, now, self._handle
                )

            if status == native.INVALID:
                raise ValueError("Invalid Raft group or voter list")
            if status != native.OK:
                raise OSError("Cannot open the Raft voter directory")

            self._drain()
        return self

    def _deliver(self, effect: native.Effect) -> None:
        if effect.kind == native.SEND:
            self._outgoing.append(
                Request(
                    effect.destination.decode(),
                    effect.data.copy(),
                    effect.ticket.number,
                    effect.ticket.instance,
                )
            )
            return

        position = LogPosition(effect.position.term, effect.position.index)
        entry = Entry(position, effect.data.copy())
        try:
            if effect.kind == native.APPLY:
                self._apply(entry)
            elif effect.kind == native.RESTORE and self._restore is not None:
                self._restore(entry)
            else:
                raise RuntimeError("The voter needs a snapshot reader")
        except Exception as error:
            raise ApplicationError(
                f"Cannot apply log index {position.index}"
            ) from error

    def _drain(self) -> None:
        effect = native.Effect()
        while True:
            result = self._lib.quorumkit_raft_peer_next(self._handle, effect)
            if result == native.EMPTY:
                return
            if result != native.OK:
                raise RuntimeError("Cannot read the next Raft effect")
            self._deliver(effect)

    def _event(self, call: Callable[..., int], *args: object) -> None:
        now = uint64(self._clock())
        try:
            result = call(self._handle, now, *args)
            if result not in (native.OK, native.INVALID, native.NOT_LEADER):
                raise RuntimeError("Raft stopped. An order may have committed")

            self._drain()
        except BaseException:
            # Never release a reply after a failed or interrupted apply.
            self._stop()
            raise

        if result == native.INVALID:
            raise ValueError("Invalid Raft event, route or time")
        if result == native.NOT_LEADER:
            raise NotLeaderError("Wait for a ready leader")

    @property
    def status(self) -> Status:
        """Read the local view. Another voter may already know more."""
        with self._call():
            view = native.View()
            if self._lib.quorumkit_raft_peer_inspect(self._handle, view):
                raise RuntimeError("Cannot inspect the Raft voter")

            return Status(
                view.term,
                view.committed,
                view.applied,
                view.deadline_ms,
                view.leader_ready,
            )

    def connect(
        self, directory: str | os.PathLike[str], *, timeout_ms: int
    ) -> None:
        """Open the TLS listener before the first event.

        Keep the roster and key separate from the log. Allow 1 to 60000
        milliseconds per exchange. Leaving the with block closes the listener.
        """
        with self._call():
            path = os.fsencode(directory)
            if not path or b"\0" in path:
                raise ValueError("Invalid TLS directory")
            if not 1 <= uint64(timeout_ms) <= 60000:
                raise ValueError("Allow 1 to 60000 ms per exchange")

            result = self._lib.quorumkit_raft_peer_connect(
                self._handle, path, timeout_ms
            )
            if result == native.UNAVAILABLE:
                raise ImportError("Build with QUORUMKIT_BUILD_TRANSPORT=ON")
            if result == native.CONFIG:
                raise OSError("Check the TLS roster, keys and provider")
            if result == native.LISTEN:
                raise OSError("Cannot bind the local Raft address")
            if result == native.INVALID:
                raise RuntimeError("Connect once before the first Raft event")
            if result != native.OK:
                self._stop()
                raise RuntimeError("Raft stopped while opening the listener")

    def step(self, wait_ms: int = 0xFFFFFFFF) -> None:
        """Wait for a packet or timer and apply any updates. Zero polls."""
        with self._call():
            if uint64(wait_ms) > 0xFFFFFFFF:
                raise OverflowError("Raft wait exceeds 32 bits of milliseconds")

            self._event(self._lib.quorumkit_raft_peer_wait, wait_ms)
            self._event(self._lib.quorumkit_raft_peer_step)

    def tick(self) -> None:
        """Run any timers due on the host clock."""
        with self._call():
            self._event(self._lib.quorumkit_raft_peer_tick)

    def propose(self, term: int, command: bytes) -> LogPosition:
        """Propose up to 64 MiB. Match position and bytes in apply for a receipt."""
        with self._call():
            position = native.Position()
            self._event(
                self._lib.quorumkit_raft_peer_submit,
                uint64(term),
                Bytes.of(command, native.MAX_COMMAND),
                position,
            )
            return LogPosition(position.term, position.index)

    def take_requests(self) -> list[Request]:
        """Take all outgoing calls. Each request owns its packet bytes."""
        with self._call():
            calls, self._outgoing = self._outgoing, []
            return calls

    def receive(self, sender: str, packet: bytes) -> bytes:
        """Deliver a request from an authenticated sender and return the reply."""
        with self._call():
            reply = Bytes()
            self._event(
                self._lib.quorumkit_raft_peer_receive,
                _name(sender),
                Bytes.of(packet, native.MAX_PACKET),
                reply,
            )
            return reply.copy()

    def complete(self, request: Request, sender: str, reply: bytes) -> None:
        """Pass the authenticated reply. Use the destination and b'' on loss."""
        with self._call():
            ticket = native.Ticket(
                uint64(request._instance), uint64(request.number)
            )
            self._event(
                self._lib.quorumkit_raft_peer_complete,
                _name(sender),
                ticket,
                Bytes.of(reply, native.MAX_PACKET),
            )

    def snapshot(self, state: bytes) -> None:
        """Save up to 64 MiB of state through the last applied entry."""
        with self._call():
            if self._restore is None:
                raise ValueError("Open the voter with a snapshot reader")

            self._event(
                self._lib.quorumkit_raft_peer_snapshot,
                Bytes.of(state, native.MAX_COMMAND),
            )
