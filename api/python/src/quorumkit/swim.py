"""When does B start suspecting the printer?

A misses C at 10 ms. B learns about it at 16 ms. With 20 ms of grace,
B's alarm should fire at 36 ms on B's clock. See SWIM §§3.1 and 4.2.

Each detector watches a fixed list of honest peers. The host checks
identities and routes, picks samples and runs the timers. A suspicion
has no effect on voting rights or disk ownership.
"""

from __future__ import annotations

import ctypes
from collections.abc import Iterable
from dataclasses import dataclass
from enum import Enum
from itertools import islice
from typing import Self

from quorumkit import _swim as native
from quorumkit._native import Bytes, uint64
from quorumkit._session import Session

__all__ = [
    "Detector",
    "Health",
    "Outcome",
    "Packet",
    "Report",
    "Result",
    "Settings",
    "Step",
    "Timer",
    "TimerKind",
    "View",
]


@dataclass(frozen=True, slots=True, kw_only=True)
class Settings:
    """Use one time unit for wait, period, grace and the local clock.

    Wait a positive time for a direct reply. Allow at least three waits
    per period. Give each suspicion a positive grace period. Send each
    report at most `copies` times, including lost packets. Agree on
    `room` across peers, from 0 to 64 reports per packet.
    """

    wait: int
    period: int
    grace: int
    copies: int
    room: int


class Health(Enum):
    """One peer's view of a node at one incarnation."""

    ALIVE = 0
    SUSPECT = 1
    DEAD = 2
    LEFT = 3


@dataclass(frozen=True, slots=True)
class Report:
    """Only the subject can raise its incarnation or announce a departure."""

    subject: int
    incarnation: int
    state: Health


@dataclass(frozen=True, slots=True)
class View:
    """When the observer learned this report on its own clock."""

    observer: int
    report: Report
    observed_at: int


@dataclass(frozen=True, slots=True)
class Packet:
    """Send the whole datagram once on an authenticated route to this node."""

    to: int
    data: bytes


class TimerKind(Enum):
    """Ask helpers, end the probe or check a suspicion."""

    ASK = 0
    DEADLINE = 1
    EXPIRE = 2


@dataclass(frozen=True, slots=True)
class Timer:
    """Return the whole token to timeout when the observer wakes up."""

    kind: TimerKind
    observer: int
    subject: int
    boot: int
    sequence: int
    incarnation: int
    due: int


class Outcome(Enum):
    """Which answer reached the observer before the deadline?"""

    MISSED = 0
    DIRECT = 1
    RELAYED = 2


@dataclass(frozen=True, slots=True)
class Result:
    """One completed probe. The incarnation comes from probe start.

    A relayed answer names the helper in `via`. A late timer can make
    `observed_at` later than `deadline`.
    """

    outcome: Outcome
    observer: int
    subject: int
    boot: int
    sequence: int
    incarnation: int
    started: int
    deadline: int
    observed_at: int
    via: int | None


@dataclass(frozen=True, slots=True)
class Step:
    """One snapshot. Replace all timers and update just the changed rows."""

    incarnation: int
    outgoing: tuple[Packet, ...]
    timers: tuple[Timer, ...]
    changes: tuple[View, ...]
    result: Result | None


def _report(row: Report) -> native.Report:
    if type(row) is not Report or type(row.state) is not Health:
        raise TypeError("Expected a SWIM report with a Health state")

    return native.Report(
        uint64(row.subject), uint64(row.incarnation), row.state.value
    )


def _timer(token: Timer) -> native.Timer:
    if type(token) is not Timer or type(token.kind) is not TimerKind:
        raise TypeError("Expected a SWIM timer with a TimerKind")

    return native.Timer(
        token.kind.value,
        uint64(token.observer),
        uint64(token.subject),
        uint64(token.boot),
        uint64(token.sequence),
        uint64(token.incarnation),
        uint64(token.due),
    )


def _result(row: native.Result) -> Result:
    outcome = Outcome(row.outcome)
    return Result(
        outcome,
        row.observer,
        row.subject,
        row.boot,
        row.sequence,
        row.incarnation,
        row.started,
        row.deadline,
        row.observed_at,
        row.via if outcome is Outcome.RELAYED else None,
    )


def _copy(step: native.Step) -> Step:
    if (
        step.packet_count > native.MAX_HELPERS
        or step.timer_count > native.MAX_PEERS + 1
        or step.change_count > native.MAX_PEERS
    ):
        raise RuntimeError("Invalid SWIM row count")

    packets = []
    for packet in step.packets[: step.packet_count]:
        if not 1 <= packet.size <= native.MAX_PACKET:
            raise RuntimeError("Invalid outgoing SWIM packet length")

        data = ctypes.string_at(packet.data, packet.size)
        packets.append(Packet(packet.to, data))

    timers = tuple(
        Timer(
            TimerKind(timer.kind),
            timer.observer,
            timer.subject,
            timer.boot,
            timer.sequence,
            timer.incarnation,
            timer.due,
        )
        for timer in step.timers[: step.timer_count]
    )

    changes = []
    for view in step.changes[: step.change_count]:
        row = view.report
        report = Report(row.subject, row.incarnation, Health(row.state))
        changes.append(View(view.observer, report, view.observed_at))

    result = _result(step.result.contents) if step.result else None
    return Step(
        step.incarnation, tuple(packets), timers, tuple(changes), result
    )


class Detector(Session):
    """Run one observer in a with block on one thread.

    Use fresh node and boot numbers on restart. Pass the initial reports
    for up to 512 other nodes from trusted discovery. Read last_step on
    entry for the whole starting view. Use one monotone clock and unsigned
    64-bit integers. Stop on clock or counter exhaustion.
    """

    def __init__(
        self,
        node: int,
        *,
        boot: int,
        now: int,
        others: Iterable[Report],
        settings: Settings,
    ) -> None:
        self._library = native.detector()
        if type(settings) is not Settings:
            raise TypeError("Expected SWIM settings")

        super().__init__(native.close)
        self._options = native.Options(
            uint64(node),
            uint64(boot),
            uint64(settings.wait),
            uint64(settings.period),
            uint64(settings.grace),
            uint64(settings.copies),
            uint64(settings.room),
        )
        self._now = uint64(now)
        self._step = native.Step()

        if isinstance(others, (str, bytes, bytearray)):
            raise TypeError("Pass a collection of SWIM reports")

        rows = tuple(islice(others, native.MAX_PEERS + 1))
        if len(rows) > native.MAX_PEERS:
            raise ValueError("Choose up to 512 SWIM peers")

        self._others = (native.Report * len(rows))(*map(_report, rows))

    def __enter__(self) -> Self:
        with self._opening():
            status = self._library.quorumkit_swim_open(
                self._options,
                self._now,
                self._others,
                len(self._others),
                self._handle,
                self._step,
            )
            native.check(status)

        return self

    @property
    def last_step(self) -> Step:
        """Copy the last successful step again. Send each packet only once."""
        with self._call():
            return _copy(self._step)

    def probe(
        self, now: int, subject: int, helpers: Iterable[int] = ()
    ) -> Step:
        """Pick a live or suspected peer and up to 16 distinct helpers."""
        with self._call():
            if isinstance(helpers, (str, bytes, bytearray)):
                raise TypeError("Pass a collection of helper IDs")

            ids = tuple(islice(helpers, native.MAX_HELPERS + 1))
            if len(ids) > native.MAX_HELPERS:
                raise ValueError("Choose up to 16 SWIM helpers")

            sample = (ctypes.c_uint64 * len(ids))(*map(uint64, ids))
            status = self._library.quorumkit_swim_probe(
                self._handle,
                uint64(now),
                uint64(subject),
                sample,
                len(sample),
                self._step,
            )
            native.check(status)

            return _copy(self._step)

    def receive(self, now: int, sender: int, data: bytes) -> Step:
        """Pass the authenticated sender and the complete SWIM1 datagram."""
        with self._call():
            packet = Bytes.of(data, native.MAX_PACKET)
            status = self._library.quorumkit_swim_receive(
                self._handle,
                uint64(now),
                uint64(sender),
                packet.data,
                packet.size,
                self._step,
            )
            native.check(status)

            return _copy(self._step)

    def timeout(self, now: int, timer: Timer) -> Step:
        """Pass the actual wake time and the original timer."""
        with self._call():
            status = self._library.quorumkit_swim_timeout(
                self._handle, uint64(now), _timer(timer), self._step
            )
            native.check(status)

            return _copy(self._step)

    def notice(self, now: int, report: Report) -> Step:
        """Record a trusted update about another node in the starting list."""
        with self._call():
            status = self._library.quorumkit_swim_notice(
                self._handle, uint64(now), _report(report), self._step
            )
            native.check(status)

            return _copy(self._step)
