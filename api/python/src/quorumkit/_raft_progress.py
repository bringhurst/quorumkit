"""Which Raft positions reached the log and the application on this open?"""

from dataclasses import dataclass
from enum import Enum

from quorumkit import _raft_peer as native


@dataclass(frozen=True, slots=True)
class LogPosition:
    """Where the leader put a command. It may still lose this entry."""

    term: int
    index: int


@dataclass(frozen=True, slots=True)
class ApplicationProgress:
    """Last command or snapshot the application finished on this open."""

    group: str
    last_update: LogPosition | None


class ImageStep(Enum):
    """Which image check or activation is still waiting on this owner?"""

    IDLE = 0
    CHECK_REOPEN = 1
    CHECK_INSTALL = 2
    ACTIVATE_REOPEN = 3
    ACTIVATE_INSTALL = 4
    REOPEN_FAILED = 5
    INSTALL_FAILED = 6


@dataclass(frozen=True, slots=True)
class LogProgress:
    """Last complete driver view. Each index includes its entry.

    first_index starts the visible suffix, even when it is empty.
    applied includes no-ops and commands waiting on the application.
    """

    snapshot: LogPosition | None
    tip: LogPosition | None
    first_index: int
    committed: int
    applied: int


@dataclass(frozen=True, slots=True)
class Diagnostics:
    """Local evidence on one open. A failed save can leave disk ahead."""

    stopped: bool
    needs_drain: bool
    image_step: ImageStep
    log: LogProgress | None
    image: LogPosition | None
    last_restore: LogPosition | None
    last_update: LogPosition | None


def _position(value: native.Position) -> LogPosition | None:
    return LogPosition(value.term, value.index) if value.index else None


def diagnostics(view: native.Diagnostics) -> Diagnostics:
    log = None
    if view.has_log:
        log = LogProgress(
            _position(view.log.snapshot),
            _position(view.log.tip),
            view.log.first_index,
            view.log.committed,
            view.log.applied,
        )

    return Diagnostics(
        view.stopped,
        view.needs_drain,
        ImageStep(view.image_step),
        log,
        _position(view.image),
        _position(view.last_restore),
        _position(view.last_update),
    )
