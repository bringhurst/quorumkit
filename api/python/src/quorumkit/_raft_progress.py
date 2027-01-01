"""Which Raft positions reached the log and the application on this open?"""

import ctypes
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


class OfferOutcome(Enum):
    """The last checked remote offer. READY means RESTORE was queued."""

    NONE = 0
    CHECKING = 1
    REFUSED = 2
    COVERED = 3
    FAILED = 4
    READY = 5


class InstallPublication(Enum):
    """Result of writing the most recently validated remote image."""

    NOT_WRITTEN = 0
    UNCHANGED = 1
    UNCERTAIN = 2
    PUBLISHED = 3


class SuffixDecision(Enum):
    """What Raft decided about entries above the cut."""

    UNDECIDED = 0
    KEEP = 1
    DISCARD = 2


class InstallStep(Enum):
    """Last completed native step. Activation runs in the host."""

    NONE = 0
    PUBLISHED = 1
    TRUNCATED = 2
    COMPACTED = 3
    LOAD_RETURNED = 4


@dataclass(frozen=True, slots=True)
class Installations:
    """Snapshot offers on this open, including retries in image_bytes.

    A covered retry updates latest and outcome. The last validated
    install still owns the publication, suffix decision, cut and first
    index before the edit. A reopen counts only in reopened.
    """

    offers: int
    image_bytes: int
    refused: int
    covered: int
    validated: int
    published: int
    ready: int
    activated: int
    reopened: int
    latest: LogPosition | None
    outcome: OfferOutcome
    publication: InstallPublication
    suffix: SuffixDecision
    through: InstallStep
    cut: LogPosition | None
    first_index: int | None


def installations(view: native.Installations) -> Installations:
    return Installations(
        view.offers,
        view.image_bytes,
        view.refused,
        view.covered,
        view.validated,
        view.published,
        view.ready,
        view.activated,
        view.reopened,
        _position(view.latest),
        OfferOutcome(view.outcome),
        InstallPublication(view.publication),
        SuffixDecision(view.suffix),
        InstallStep(view.through),
        _position(view.cut),
        view.first_index or None,
    )


@dataclass(frozen=True, slots=True)
class SnapshotTransfers:
    """Whole outbound snapshot packets on this open voter.

    A retry repeats a cut on one replication row. A decoded reply may
    be late or negative. Check the receiver for actual activation.
    """

    encoded: int
    request_bytes: int
    peak_request_bytes: int
    retries: int
    retry_bytes: int
    outstanding: int
    replies: int
    no_reply: int
    paced: int
    saturated: bool
    latest: LogPosition | None


def transfers(row: native.SnapshotTransfers) -> SnapshotTransfers:
    return SnapshotTransfers(
        row.encoded,
        row.request_bytes,
        row.peak_request_bytes,
        row.retries,
        row.retry_bytes,
        row.outstanding,
        row.replies,
        row.no_reply,
        row.paced,
        row.saturated,
        _position(row.latest),
    )


class SnapshotAction(Enum):
    """Reason to wait or request a new local snapshot."""

    UNCHANGED = 1
    CLOCK_LIMIT = 2
    WAIT = 3
    MISSING_BYTES = 4
    MANUAL = 5
    PRESSURE = 6
    RECOVERED = 7
    AGE = 8
    ENTRIES = 9
    BYTES = 10


class SaveResult(Enum):
    """One local capture. An uncertain publication needs a fresh open."""

    COMPLETE = 1
    NO_READER = 2
    TOO_LARGE = 3
    REFUSED = 4
    SELECTION_FAILED = 5
    ENCODING_FAILED = 6
    UNCHANGED = 7
    UNCERTAIN = 8
    PUBLISHED_INCOMPLETE = 9


@dataclass(frozen=True, slots=True)
class SnapshotSave:
    """A local save at owner_ms. Host durations use nanoseconds.

    trigger records the reason at admission. Direct saves use MANUAL.
    cut is absent until the driver chooses a position. image_bytes
    excludes file framing and is zero if encoding never finished.
    """

    result: SaveResult
    trigger: SnapshotAction
    cut: LogPosition | None
    owner_ms: int
    state_bytes: int
    image_bytes: int
    elapsed_ns: int
    encode_ns: int
    publish_ns: int


@dataclass(frozen=True, slots=True)
class SnapshotSaves:
    """First 16 attempts since the last take and the count dropped after."""

    records: tuple[SnapshotSave, ...]
    dropped: int


def _save(row: native.SnapshotSave) -> SnapshotSave:
    return SnapshotSave(
        SaveResult(row.result),
        SnapshotAction(row.trigger),
        _position(row.cut),
        row.owner_ms,
        row.state_bytes,
        row.image_bytes,
        row.elapsed_ns,
        row.encode_ns,
        row.publish_ns,
    )


class SaveReports:
    """Keep a final batch when an error releases the native handle."""

    def __init__(self, lib: ctypes.CDLL) -> None:
        self._lib = lib
        self._last = native.SnapshotSave()
        self._batch = native.SnapshotSaves()
        self._final = native.SnapshotSaves()

    def finish(self, handle: ctypes.c_void_p) -> None:
        self._lib.quorumkit_raft_peer_latest_save(handle, self._last)
        self._lib.quorumkit_raft_peer_take_saves(handle, self._final)

    def latest(self, handle: ctypes.c_void_p) -> SnapshotSave | None:
        if handle:
            status = self._lib.quorumkit_raft_peer_latest_save(
                handle, self._last
            )
            if status == native.EMPTY:
                return None
            if status != native.OK:
                raise RuntimeError("Cannot read the last snapshot save")
        return _save(self._last) if self._last.result else None

    def take(self, handle: ctypes.c_void_p) -> SnapshotSaves:
        batch = self._batch
        # A failed tuple allocation must leave the original records for retry.
        if not batch.count and not batch.dropped:
            if not handle:
                batch = self._final
            elif self._lib.quorumkit_raft_peer_take_saves(handle, batch):
                raise RuntimeError("Cannot read snapshot saves")

        records = tuple(_save(batch.records[i]) for i in range(batch.count))
        result = SnapshotSaves(records, batch.dropped)
        batch.count = 0
        batch.dropped = 0
        return result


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
