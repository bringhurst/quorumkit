"""Can the printer and the fee book stage snapshots on the same disk?

Share one pool across voters. Freeze only after admission. A worker can
encode an immutable copy while the voter handles the next fee.
"""

from __future__ import annotations

import sys
from dataclasses import dataclass
from enum import Enum
from threading import Lock
from typing import Self

from quorumkit import _raft_peer as native
from quorumkit._live import BusyError, Peer
from quorumkit._native import uint64
from quorumkit._raft_progress import LogPosition, _position
from quorumkit._session import Session
from quorumkit._snapshot_policy import (
    SnapshotAction,
    SnapshotCheck,
    SnapshotPolicy,
)

if sys.version_info >= (3, 12):
    from typing import override
else:
    from typing_extensions import override


@dataclass(frozen=True, slots=True)
class SnapshotRate:
    """Pace local staging. The burst must cover a whole stage."""

    bytes_per_second: int
    burst_bytes: int


@dataclass(frozen=True, slots=True)
class SnapshotGrace:
    """Delay routine cuts during replay until either limit is reached.

    Count voter milliseconds from the first delay above this base.
    Include applied and waiting log bytes. Both limits must be positive.
    """

    max_delay_ms: int
    max_log_bytes: int


@dataclass(frozen=True, slots=True, kw_only=True)
class SnapshotRequest:
    """Reserve for one capture through at least minimum in this group.

    Zero asks for a new cut. Use the voter clock for deadline_ms. Include
    the frozen state, output and scratch space in host_bytes. The native
    writer charges its own records and rounds the file up to block_bytes.
    An unknown free_bytes defers the job. The host enforces max_state_bytes
    during encoding and checks the complete candidate before publication.
    """

    policy: SnapshotPolicy
    check: SnapshotCheck
    max_state_bytes: int
    host_bytes: int
    growth_bytes: int
    block_bytes: int
    deadline_ms: int
    free_bytes: int | None
    minimum: int = 0
    grace: SnapshotGrace | None = None

    def _native(self) -> native.CaptureRequest:
        if not isinstance(self.policy, SnapshotPolicy) or not isinstance(
            self.check, SnapshotCheck
        ):
            raise TypeError("Pass a SnapshotPolicy and a SnapshotCheck")

        grace = native.CaptureGrace()
        if self.grace is not None:
            if not isinstance(self.grace, SnapshotGrace):
                raise TypeError("Pass a SnapshotGrace or None")
            grace.max_delay_ms = uint64(self.grace.max_delay_ms)
            grace.max_log_bytes = uint64(self.grace.max_log_bytes)

        return native.CaptureRequest(
            self.policy._native(),
            self.check.value,
            uint64(self.max_state_bytes),
            uint64(self.host_bytes),
            uint64(self.growth_bytes),
            uint64(self.block_bytes),
            uint64(self.minimum),
            uint64(self.deadline_ms),
            self.free_bytes is not None,
            0 if self.free_bytes is None else uint64(self.free_bytes),
            has_grace=self.grace is not None,
            grace=grace,
        )


class SnapshotSkip(Enum):
    """Why did this check leave the encoder idle?"""

    UNCHANGED = 2
    WAIT = 3
    MISSING_BYTES = 4
    EXPIRED = 5
    CONTENDED = 6
    RUNNING = 7
    FULL = 8
    MEMORY = 9
    STAGING = 10
    UNKNOWN_SPACE = 11
    RESERVE = 12
    PACED = 13
    CLOCK_LIMIT = 14
    BEHIND = 15
    BACKOFF = 16
    REPLAY = 17


@dataclass(frozen=True, slots=True)
class SnapshotSkipped:
    """Only UNCHANGED reports a published base. Retry on the owner clock."""

    reason: SnapshotSkip
    base: int | None = None
    retry_ms: int | None = None


class SnapshotPlace(Enum):
    """Which request can proceed on this open voter?"""

    BEHIND = 1
    COVERED = 2
    JOIN = 3
    DEFER = 4
    READY = 5


@dataclass(frozen=True, slots=True)
class SnapshotWait:
    """An original target on one voter. Dropping it leaves the job alone."""

    _instance: int
    target: int


@dataclass(frozen=True, slots=True)
class SnapshotInterest:
    """Current durable base and greatest pending minimum across all callers.

    READY, JOIN and DEFER have a wait to check again. BEHIND means the
    target has yet to apply. Only COVERED means the base covers it.
    """

    place: SnapshotPlace
    base: LogPosition | None
    wanted: int | None
    wait: SnapshotWait | None


def _check(peer: Peer, status: int) -> None:
    if status == native.INVALID:
        raise ValueError("Invalid snapshot request, clock or reader")
    if status == native.STALE:
        raise ValueError("Snapshot wait belongs to a different voter open")
    if status == native.BUSY:
        raise BusyError("Finish earlier Raft work first")
    if status != native.OK:
        peer._stop()
        raise RuntimeError("Cannot check the Raft log")


def _interest(out: native.CaptureInterest) -> SnapshotInterest:
    wait = out.wait
    return SnapshotInterest(
        SnapshotPlace(out.place),
        _position(out.base),
        out.wanted or None,
        SnapshotWait(wait.instance, wait.target) if wait.instance else None,
    )


class SnapshotPool(Session):
    """One process allowance for one volume and one monotone clock.

    Enter once and share the open pool with voter threads. Account for
    other processes separately. Closing the pool stops new reservations.
    Each outstanding ticket keeps its own credit until its block ends.
    """

    def __init__(
        self,
        *,
        jobs: int,
        memory_bytes: int,
        staging_bytes: int,
        reserve_bytes: int,
        pace: SnapshotRate | None = None,
    ) -> None:
        self._lib = native.library()
        super().__init__(self._lib.quorumkit_raft_capture_pool_close)
        self._lease = Lock()
        if not 1 <= uint64(jobs) <= 4096:
            raise ValueError("Use 1 to 4096 capture slots")

        rate = burst = 0
        if pace is not None:
            rate = uint64(pace.bytes_per_second)
            burst = uint64(pace.burst_bytes)
            if not rate or not burst:
                raise ValueError("Use a positive snapshot rate and burst")

        self._limits = native.CaptureLimits(
            jobs,
            uint64(memory_bytes),
            uint64(staging_bytes),
            uint64(reserve_bytes),
            rate,
            burst,
        )

    def __enter__(self) -> Self:
        with self._opening(), self._lease:
            status = self._lib.quorumkit_raft_capture_pool_open(
                self._limits, self._handle
            )
            if status == native.BUSY:
                raise MemoryError("Cannot allocate snapshot pool")
            if status != native.OK:
                raise ValueError("Invalid snapshot pool limits")
        return self

    @override
    def _stop(self) -> None:
        with self._lease:
            super()._stop()

    @staticmethod
    def ask(peer: Peer, minimum: int = 0) -> SnapshotInterest:
        """Request a cut without starting a writer. Zero selects applied.

        On READY try to reserve through wanted. A future minimum stays
        with the caller until the owner has applied it.
        """
        with peer._call():
            out = native.CaptureInterest()
            status = peer._lib.quorumkit_raft_peer_request_capture(
                peer._handle, uint64(peer._clock()), uint64(minimum), out
            )
            _check(peer, status)
            return _interest(out)

    @staticmethod
    def check(peer: Peer, wait: SnapshotWait) -> SnapshotInterest:
        """Check the same target after another event on the original voter."""
        if type(wait) is not SnapshotWait:
            raise TypeError("Pass a snapshot wait")
        with peer._call():
            out = native.CaptureInterest()
            token = native.CaptureWait(
                uint64(wait._instance), uint64(wait.target)
            )
            status = peer._lib.quorumkit_raft_peer_check_capture(
                peer._handle, uint64(peer._clock()), token, out
            )
            _check(peer, status)
            return _interest(out)

    def reserve(self, peer: Peer, request: SnapshotRequest) -> SnapshotTicket:
        """Use ``with pool.reserve(peer, request) as job`` on the voter.

        A SnapshotSkipped needs no encoder. For a SnapshotTicket freeze
        the application before the next voter event. Finish the worker
        and release its buffers before leaving the block.
        """
        return SnapshotTicket(self, peer, request)

    def _reserve(
        self,
        peer: Peer,
        request: native.CaptureRequest,
        offer: native.CaptureAdmission,
    ) -> None:
        # Sample before borrowing the pool. No callback or disk call
        # can hold up a competing voter or race a close of the handle.
        now = uint64(peer._clock())
        if not self._lease.acquire(blocking=False):
            offer.outcome = SnapshotSkip.CONTENDED.value
            return
        try:
            if not self._handle:
                raise RuntimeError("Use an open snapshot pool")
            status = self._lib.quorumkit_raft_peer_reserve_capture(
                peer._handle, self._handle, now, request, offer
            )
        finally:
            self._lease.release()

        _check(peer, status)


class SnapshotTicket(Session):
    """One right to publish the frozen state through index, on this open."""

    def __init__(
        self, pool: SnapshotPool, peer: Peer, request: SnapshotRequest
    ) -> None:
        super().__init__(pool._lib.quorumkit_raft_capture_ticket_close)
        self._pool = pool
        self._peer = peer
        self._request = request._native()
        self._offer = native.CaptureAdmission()
        # Bind the result slot before the call. An exception on return
        # must still release a ticket the native owner already issued.
        self._handle = self._offer.ticket
        self._spent = False

    def __enter__(self) -> Self | SnapshotSkipped:
        with self._opening(), self._peer._call():
            self._pool._reserve(self._peer, self._request, self._offer)
            if not self._handle:
                return SnapshotSkipped(
                    SnapshotSkip(self._offer.outcome),
                    self._offer.index or None,
                    self._offer.retry_ms or None,
                )
        return self

    @property
    def index(self) -> int:
        """Last applied entry included in the frozen state."""
        return int(self._offer.index)

    @property
    def trigger(self) -> SnapshotAction:
        """Which threshold or request started the capture?"""
        return SnapshotAction(self._offer.trigger)

    def publish(self, state: bytes) -> LogPosition | None:
        """Return the durable cut. None means the job expired or went stale.

        On BusyError after an unchanged save, release the ticket and
        reserve again for the retry time on the voter clock.
        """
        with self._call(), self._peer._call():
            if self._spent:
                raise RuntimeError("Snapshot ticket already spent")
            if type(state) is not bytes:
                raise TypeError("Encode the value as bytes")

            self._spent = True
            cut = native.Position()
            # Borrow immutable bytes through the call. The block holds
            # the credit while the client still owns the encoder output.
            status = self._peer._run(
                self._peer._lib.quorumkit_raft_peer_publish_capture,
                self._handle,
                native.SnapshotBytes(state, len(state)),
                cut,
            )
            if status == native.STALE:
                return None
            if status == native.SNAPSHOT_TOO_LARGE:
                raise ValueError("Snapshot exceeds the declared encoder limit")
            if status == native.BUSY:
                raise BusyError("Finish earlier Raft work first")
            if status != native.OK:
                raise ValueError("Invalid snapshot ticket or clock")
            return LogPosition(cut.term, cut.index)
