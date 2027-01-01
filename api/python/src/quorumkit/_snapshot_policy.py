"""Which fee owns the age alarm? Read the same log sample the driver checked."""

from dataclasses import dataclass
from enum import Enum

from quorumkit import _raft_peer as native
from quorumkit._native import uint64
from quorumkit._raft_progress import LogPosition, SnapshotAction, _position


def _limit(value: int | None) -> native.Threshold:
    if value is None:
        return native.Threshold(False, 0)
    if not uint64(value):
        raise ValueError("Use a positive snapshot threshold")
    return native.Threshold(True, value)


@dataclass(frozen=True, slots=True)
class SnapshotRate:
    """Pace a staging pool or one voter's outbound snapshot packets.

    A burst must cover one full stage or the largest legal packet.
    The writer and sender have separate credit.
    """

    bytes_per_second: int
    burst_bytes: int


@dataclass(frozen=True, slots=True)
class SnapshotPolicy:
    """Leave a threshold absent to disable it. The gap counts applied entries."""

    max_log_entries: int | None = None
    max_log_bytes: int | None = None
    max_age_ms: int | None = None
    min_gap: int = 1

    def _native(self) -> native.Policy:
        return native.Policy(
            _limit(self.max_log_entries),
            _limit(self.max_log_bytes),
            _limit(self.max_age_ms),
            uint64(self.min_gap),
        )


class SnapshotCheck(Enum):
    """Manual and pressure checks can bypass the minimum entry gap."""

    ROUTINE = 0
    MANUAL = 1
    PRESSURE = 2


@dataclass(frozen=True, slots=True)
class LogSize:
    """One interval of entries and their encoded size when known."""

    entries: int
    bytes: int | None


@dataclass(frozen=True, slots=True)
class LogUsage:
    """Log above the snapshot. The applied index ends since_snapshot.

    waiting starts at the following entry. latest_change counts commands
    and voter changes. A surviving fee can have no known oldest_ms on
    this owner's clock.
    """

    snapshot: LogPosition | None
    applied: int
    tip: LogPosition | None
    since_snapshot: LogSize
    waiting: LogSize
    latest_change: int | None
    oldest_ms: int | None


@dataclass(frozen=True, slots=True)
class SnapshotPlan:
    """Local decision, sampled prefix and next alarm on the peer clock."""

    action: SnapshotAction
    usage: LogUsage
    deadline_ms: int | None

    @property
    def due(self) -> bool:
        """The host can request a capture after reserving space."""
        return self.action in (
            SnapshotAction.MANUAL,
            SnapshotAction.PRESSURE,
            SnapshotAction.RECOVERED,
            SnapshotAction.AGE,
            SnapshotAction.ENTRIES,
            SnapshotAction.BYTES,
        )


def plan(value: native.Advice) -> SnapshotPlan:
    measured = LogSize(
        value.applied - value.snapshot.index,
        value.applied_bytes if value.has_bytes else None,
    )
    waiting = LogSize(
        value.tip.index - value.applied,
        value.waiting_bytes if value.has_bytes else None,
    )
    usage = LogUsage(
        _position(value.snapshot),
        value.applied,
        _position(value.tip),
        measured,
        waiting,
        value.latest_change or None,
        value.oldest_ms if value.has_oldest else None,
    )
    # A change can start at tick zero. A future deadline cannot be zero.
    return SnapshotPlan(
        SnapshotAction(value.decision.action),
        usage,
        value.decision.deadline_ms or None,
    )
