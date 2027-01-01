"""When can B change the sign? Apply each committed entry before replying.

One Peer runs the native Raft driver on the host's thread. Connect it to
TLS or use your own authenticated transport. See Raft §5.3 and §7 for log
replication and snapshots.
"""

from __future__ import annotations

import ctypes
import os
import sys
import time
from collections.abc import Callable, Sequence
from dataclasses import dataclass, field
from enum import Enum
from threading import Lock
from typing import Generic, Self, TypeVar

from quorumkit import _raft_peer as native
from quorumkit._native import Bytes, uint64
from quorumkit._raft_progress import (
    ApplicationProgress,
    Diagnostics,
    Installations,
    LogPosition,
    SaveReports,
    SnapshotSave,
    SnapshotSaves,
    SnapshotTransfers,
)
from quorumkit._raft_progress import diagnostics as _diagnostics
from quorumkit._raft_progress import installations as _installations
from quorumkit._raft_progress import transfers as _transfers
from quorumkit._session import Session
from quorumkit._snapshot_policy import (
    SnapshotCheck,
    SnapshotPlan,
    SnapshotPolicy,
    SnapshotRate,
    plan,
)
from quorumkit._transfer_pool import Hold, TransferPool
from quorumkit._voters import encode_name as _name

if sys.version_info >= (3, 12):
    from typing import override
else:
    from typing_extensions import override


class NotLeaderError(RuntimeError):
    """This voter refused the call. Find the current leader."""


class BusyError(RuntimeError):
    """Earlier entries or a voter change still need to finish."""


class StaleMembershipError(RuntimeError):
    """Read membership on the current leader and check the approval again."""


class WriteCancelledError(RuntimeError):
    """The command never entered Raft. A retry is safe."""


class OutcomeUnknownError(RuntimeError):
    """The leader took the request. It may still commit. Check before retrying."""


class ApplicationError(RuntimeError):
    """An application callback failed. The local driver has stopped."""


@dataclass(frozen=True, slots=True)
class QuorumRead:
    """One application read on the peer that started it."""

    _instance: int
    _number: int


@dataclass(frozen=True, slots=True)
class MembershipRead:
    """Pass this to check_membership on the peer that started the read."""

    _instance: int
    _number: int


@dataclass(frozen=True, slots=True)
class Membership:
    """Applied voter lists and the leader's current target, if any.

    The configuration index names the last applied voter entry or the
    snapshot base. A joint configuration needs a majority of each list.
    """

    group: str
    term: int
    applied: int
    configuration_index: int
    voters: tuple[str, ...]
    old_voters: tuple[str, ...]
    target: tuple[str, ...] | None

    @property
    def stable(self) -> bool:
        """One applied voter list with no change in progress at the read."""
        return not self.old_voters and self.target is None


@dataclass(frozen=True, slots=True)
class VoterChange:
    """One admitted attempt. Stopping the wait leaves Raft running."""

    _instance: int
    _number: int


@dataclass(frozen=True, slots=True)
class CommitPosition:
    """Pair an applied command, snapshot or voter entry with its group.

    The index starts at one and counts every log entry. Give each new
    history a fresh group name so old positions cannot cross histories.
    """

    group: str
    position: LogPosition


R = TypeVar("R")


@dataclass(frozen=True, slots=True)
class Applied(Generic[R]):
    """The result saved at one committed position in the group."""

    commit: CommitPosition
    result: R


class WriteOutcome(Enum):
    """Only CANCELLED rules out a write. Check the request ID on UNKNOWN."""

    CANCELLED = native.CANCELLED
    UNKNOWN = native.UNKNOWN
    APPLIED = native.OK


class Write(Session):
    """Use ``with peer.queue_write(...) as write`` on the voter thread.

    Share write.cancel with the caller. The owner drives the voter and
    keeps the block open through the last call. Exiting releases the write.
    """

    def __init__(
        self, peer: Peer, term: int, command: bytes, deadline_ms: int
    ) -> None:
        if not isinstance(peer, Peer):
            raise TypeError("Pass a live Raft peer")

        self._lib = native.library()
        super().__init__(self._lib.quorumkit_raft_write_close)
        self._peer = peer
        self._term = uint64(term)
        self._deadline = uint64(deadline_ms)
        self._command = command
        self._lock = Lock()

    def __enter__(self) -> Self:
        with self._opening(), self._peer._call():
            command = Bytes.of(self._command, native.MAX_COMMAND)
            with self._lock:
                status = self._lib.quorumkit_raft_peer_queue_write(
                    self._peer._handle,
                    self._term,
                    self._deadline,
                    command,
                    self._handle,
                )

            self._command = b""
            self._peer._ready(status)
        return self

    def cancel(self) -> WriteOutcome:
        """Stop waiting from any thread. The first answer stands."""
        # Hold the lock only against open and close. A slow save or an
        # application callback on the owner must leave cancellation free.
        with self._lock:
            if not self._handle:
                raise RuntimeError("Use an open write")

            return WriteOutcome(
                self._lib.quorumkit_raft_write_cancel(self._handle)
            )

    @override
    def _stop(self) -> None:
        with self._lock:
            super()._stop()


@dataclass(frozen=True, slots=True)
class Entry:
    """A committed command or a snapshot through this position."""

    position: LogPosition
    data: bytes


@dataclass(frozen=True, slots=True)
class Request:
    """Send data to this destination. Keep the request to match the reply.

    Keep it with the transport until it drops the bytes. A pooled snapshot
    holds its slot through completion and the last request reference.
    """

    destination: str
    data: bytes
    number: int
    _instance: int = field(repr=False)
    _hold: Hold | None = field(default=None, repr=False, compare=False)


@dataclass(frozen=True, slots=True)
class Status:
    """Local Raft progress and the next deadline on the host clock.

    The last leader seen in this term is a routing hint. During a
    transfer the leader refuses new proposals until the attempt ends.
    """

    term: int
    committed: int
    applied: int
    deadline_ms: int
    leader_ready: bool
    known_leader: str | None
    transferring: bool


def _directory(path: str | os.PathLike[str]) -> bytes:
    directory = os.fsencode(path)
    if not directory or b"\0" in directory:
        raise ValueError("Invalid voter directory")

    return directory


def _guard(expected: Membership) -> native.Membership:
    if type(expected) is not Membership:
        raise TypeError("Pass the approved membership")
    if not expected.stable:
        raise StaleMembershipError("Get a stable voter list first")

    voters = expected.voters
    if type(voters) is not tuple or not 1 <= len(voters) <= 512:
        raise ValueError("Expected a tuple of 1 to 512 voters")

    # ctypes keeps the strings and pointer array alive with the structure.
    names = (ctypes.c_char_p * len(voters))(*map(_name, voters))
    return native.Membership(
        _name(expected.group),
        uint64(expected.term),
        uint64(expected.applied),
        uint64(expected.configuration_index),
        native.Names(names, len(names)),
    )


def _now() -> int:
    return time.monotonic_ns() // 1_000_000


Activate = Callable[[], None]
PrepareRestore = Callable[[Entry], Activate]


class Peer(Session):
    """Drive one durable voter in a with block on one thread.

    Pass bootstrap for a new voter or join_as_learner=True for a new
    learner. Omit both to recover the directory. Start the application
    from its initial state before opening. Apply entries in order and
    restore snapshots through their last included position. Give
    prepare_restore the same snapshot_format on every peer. Decode into
    private state and return a function that activates it after the save.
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
        prepare_restore: PrepareRestore | None = None,
        snapshot_format: str | None = None,
        bootstrap: Sequence[str] | None = None,
        join_as_learner: bool = False,
        clock_ms: Callable[[], int] = _now,
    ) -> None:
        lib = native.library()
        final = native.Diagnostics()
        installs = native.Installations()
        transfers = native.SnapshotTransfers()
        saves = SaveReports(lib)

        def close(handle: ctypes.c_void_p) -> None:
            # Session has detached the handle. Keep the unfinished callback
            # visible after releasing the lease, even during an exception.
            try:
                if (
                    lib.quorumkit_raft_peer_diagnostics(handle, final)
                    == native.OK
                ):
                    final.stopped = True
                lib.quorumkit_raft_peer_installations(handle, installs)
                lib.quorumkit_raft_peer_snapshot_transfers(handle, transfers)
                saves.finish(handle)
            finally:
                lib.quorumkit_raft_peer_close(handle)

        super().__init__(close)
        self._lib = lib
        self._final = final
        self._installs = installs
        self._transfers = transfers
        self._saves = saves
        self._group = _name(group)
        self._last_update: LogPosition | None = None
        self._local = _name(local)
        self._directory = _directory(directory)

        if type(join_as_learner) is not bool:
            raise TypeError("Pass True or False for join_as_learner")
        if join_as_learner and bootstrap is not None:
            raise ValueError("A learner starts without a voter list")

        self._learner = join_as_learner
        self._voters = None
        if bootstrap is not None:
            if isinstance(bootstrap, str) or not 1 <= len(bootstrap) <= 512:
                raise ValueError("Pass a list of 1 to 512 voters")

            self._voters = tuple(_name(voter) for voter in bootstrap)

        self._apply = apply
        if (prepare_restore is None) != (snapshot_format is None):
            raise ValueError(
                "Pass a snapshot format and restore callback together"
            )

        self._snapshot_format = (
            None if snapshot_format is None else _name(snapshot_format)
        )
        self._prepare_restore = prepare_restore
        self._clock = clock_ms
        self._outgoing: list[Request] = []
        self._shared_transfers = False

    @override
    def _stop(self) -> None:
        # Uncollected packets cannot leave after close. A request already
        # handed to the caller owns its own reference to the transfer slot.
        self._outgoing.clear()
        super()._stop()

    @staticmethod
    def retire(
        local: str, directory: str | os.PathLike[str], current: Membership
    ) -> None:
        """Permanently retire a closed store after removing this voter.

        Read membership on the leader after removal. Exclude other changes
        from that read through retirement. The disk keeps its log. Never
        reuse the peer name. Retry a lost reply with the same view.
        """
        result = native.library().quorumkit_raft_peer_retire(
            _name(local), _directory(directory), _guard(current)
        )
        if result == native.STALE:
            raise StaleMembershipError("Read membership again")
        if result == native.INVALID:
            raise ValueError("Invalid Raft membership or peer")
        if result != native.OK:
            raise OSError("Cannot retire the Raft voter directory")

    def __enter__(self) -> Self:
        with self._opening():
            start = native.JOIN_AS_LEARNER if self._learner else native.REOPEN
            voters = native.Names()
            if self._voters is not None:
                start = native.BOOTSTRAP
                count = len(self._voters)
                names = (ctypes.c_char_p * count)(*self._voters)
                voters = native.Names(names, count)

            options = native.Options(
                self._group,
                self._local,
                self._directory,
                start,
                voters,
                self._snapshot_format,
            )
            status = self._lib.quorumkit_raft_peer_open(
                options, uint64(self._clock()), self._handle
            )

            if status == native.INVALID:
                raise ValueError("Invalid Raft group or voter list")
            if status != native.OK:
                raise OSError("Cannot open the Raft voter directory")

            self._drain()
        return self

    def _deliver(
        self, effect: native.Effect, activate: Activate | None
    ) -> None:
        if effect.kind == native.SEND:
            hold = None
            if self._shared_transfers:
                hold = Hold.take(self._handle, effect.ticket)
            self._outgoing.append(
                Request(
                    effect.destination.decode(),
                    effect.data.copy(),
                    effect.ticket.number,
                    effect.ticket.instance,
                    hold,
                )
            )
            return

        position = LogPosition(effect.position.term, effect.position.index)
        try:
            if effect.kind == native.APPLY:
                self._apply(Entry(position, effect.data.copy()))
            elif effect.kind == native.RESTORE and activate is not None:
                activate()
            else:
                raise RuntimeError("The voter needs a snapshot reader")
        except Exception as error:
            raise ApplicationError(
                f"Cannot apply log index {position.index} in {self._group.decode()}"
            ) from error

        # A failed or interrupted callback leaves the previous position
        # available after the native handle closes.
        self._last_update = position

    def _prepare(self, effect: native.Effect) -> Activate:
        position = LogPosition(effect.position.term, effect.position.index)
        try:
            if self._prepare_restore is None:
                raise RuntimeError("The voter needs a snapshot reader")
            activate = self._prepare_restore(
                Entry(position, effect.data.copy())
            )
            if not callable(activate):
                raise TypeError("Return a function to activate the image")
        except Exception as error:
            raise ApplicationError(
                f"Cannot prepare snapshot {position.index} in {self._group.decode()}"
            ) from error

        result = self._lib.quorumkit_raft_peer_prepared(
            self._handle, effect.ticket
        )
        if result != native.OK:
            raise OSError("Cannot publish or reopen the Raft snapshot")
        return activate

    def _drain(self) -> None:
        # Only this drain owns the private candidate. A failed save drops
        # it without touching application state or advancing progress.
        activate: Activate | None = None
        effect = native.Effect()
        while True:
            result = self._lib.quorumkit_raft_peer_next(self._handle, effect)
            if result == native.EMPTY:
                return
            if result != native.OK:
                raise RuntimeError("Cannot read the next Raft effect")
            if effect.kind == native.PREPARE_IMAGE:
                activate = self._prepare(effect)
            else:
                self._deliver(effect, activate)
                if effect.kind == native.RESTORE:
                    activate = None

    def _run(self, call: Callable[..., int], *args: object) -> int:
        now = uint64(self._clock())
        try:
            result = call(self._handle, now, *args)
            if result not in (
                native.OK,
                native.INVALID,
                native.NOT_LEADER,
                native.BUSY,
                native.STALE,
                native.CANCELLED,
                native.SNAPSHOT_TOO_LARGE,
            ):
                raise RuntimeError("Raft stopped. A request may have committed")

            self._drain()
            return result
        except BaseException:
            # Never release a reply after a failed or interrupted apply.
            self._stop()
            raise

    def _event(self, call: Callable[..., int], *args: object) -> None:
        result = self._run(call, *args)
        if result == native.SNAPSHOT_TOO_LARGE:
            raise ValueError("Snapshot exceeds the state limit")
        if result == native.INVALID:
            raise ValueError("Invalid Raft event, route or time")
        if result == native.NOT_LEADER:
            raise NotLeaderError("Wait for a ready leader")
        if result == native.BUSY:
            raise BusyError("Finish earlier Raft work first")
        if result == native.STALE:
            raise StaleMembershipError("Read membership again")
        if result == native.CANCELLED:
            raise WriteCancelledError(
                "The write was cancelled before admission"
            )

    @property
    def diagnostics(self) -> Diagnostics:
        """Copy the log and application positions, even after a stop.

        A read here cannot acknowledge an update or release a reply.
        A failed reopen can leave the log view unavailable.
        """
        self._check_owner()
        if self._final.stopped:
            return _diagnostics(self._final)

        with self._call():
            view = native.Diagnostics()
            if self._lib.quorumkit_raft_peer_diagnostics(self._handle, view):
                raise RuntimeError("Cannot read Raft diagnostics")
            return _diagnostics(view)

    @property
    def snapshot_transfers(self) -> SnapshotTransfers:
        """Copy sender counters without completing any calls."""
        self._check_owner()
        if self._final.stopped:
            return _transfers(self._transfers)

        with self._call():
            view = native.SnapshotTransfers()
            if self._lib.quorumkit_raft_peer_snapshot_transfers(
                self._handle, view
            ):
                raise RuntimeError("Cannot read Raft snapshot transfers")
            return _transfers(view)

    @property
    def installations(self) -> Installations:
        """Copy receiver progress even after a decoder or activation failed."""
        self._check_owner()
        if self._final.stopped:
            return _installations(self._installs)

        with self._call():
            view = native.Installations()
            if self._lib.quorumkit_raft_peer_installations(self._handle, view):
                raise RuntimeError("Cannot read Raft install progress")
            return _installations(view)

    @property
    def progress(self) -> ApplicationProgress:
        """Report the group and last successful update even after failure.

        A new voter starts with no updates. No-ops and voter changes
        skip the application. Later commands may have committed.
        """
        self._check_owner()
        return ApplicationProgress(self._group.decode(), self._last_update)

    @property
    def status(self) -> Status:
        """Read the local view. Another voter may already know more."""
        with self._call():
            view = native.View()
            if self._lib.quorumkit_raft_peer_inspect(self._handle, view):
                raise RuntimeError("Cannot inspect the Raft voter")

            # Read both views in one turn. Copy the name before the next
            # event can change the leader or close the peer.
            leader = ctypes.c_char_p()
            transferring = ctypes.c_bool()
            if self._lib.quorumkit_raft_peer_leadership(
                self._handle, leader, transferring
            ):
                raise RuntimeError("Cannot inspect Raft leadership")

            name = leader.value
            return Status(
                view.term,
                view.committed,
                view.applied,
                view.deadline_ms,
                view.leader_ready,
                name.decode() if name is not None else None,
                transferring.value,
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
        """Propose up to 64 MiB. Match position and bytes before replying."""
        with self._call():
            position = native.Position()
            self._event(
                self._lib.quorumkit_raft_peer_submit,
                uint64(term),
                Bytes.of(command, native.MAX_COMMAND),
                position,
            )
            return LogPosition(position.term, position.index)

    def queue_write(
        self, term: int, command: bytes, *, deadline_ms: int
    ) -> Write:
        """Enter the with block to queue up to 64 MiB on the leader.

        Use one absolute deadline on the peer's monotonic clock for the
        queue, admission, commit and application. The host sets queue size
        and order. Only the issuing peer can start or check this write.
        """
        return Write(self, term, command, deadline_ms)

    def start_write(self, write: Write) -> LogPosition:
        """Start once. The proposal may commit after the caller hangs up."""
        if type(write) is not Write:
            raise TypeError("Pass a queued write")

        with self._call(), write._call():
            position = native.Position()
            self._event(
                self._lib.quorumkit_raft_peer_start_write,
                write._handle,
                position,
            )
            return LogPosition(position.term, position.index)

    def check_write(
        self, write: Write, saved: Callable[[LogPosition], R]
    ) -> Applied[R] | None:
        """Drive the voter on None. On success look up the saved result.

        Use the result from this entry. Later commands can change the
        state. A timeout or term change after admission raises
        OutcomeUnknownError. Check the request ID before retrying.
        """
        if type(write) is not Write:
            raise TypeError("Pass a queued write")

        with self._call(), write._call():
            commit = native.CommitPosition()
            status = self._lib.quorumkit_raft_peer_check_write(
                self._handle, uint64(self._clock()), write._handle, commit
            )
            if not self._ready(status):
                return None

            position = LogPosition(commit.position.term, commit.position.index)
            return Applied(
                CommitPosition(commit.group.decode(), position), saved(position)
            )

    def transfer_to(self, term: int, target: str) -> None:
        """Ask another voter to campaign after it catches up.

        Keep driving until status names the target in a later term or
        the deadline passes. Stopping the wait leaves the election running.
        """
        with self._call():
            self._event(
                self._lib.quorumkit_raft_peer_transfer,
                uint64(term),
                _name(target),
            )

    def has_applied(self, commit: CommitPosition) -> bool:
        """Can this voter read through a known commit in its group?

        Use a position from application or check_change. A proposal can
        still be lost. Keep driving the voter on False. True includes the
        entry and possibly later ones. This makes no quorum request.
        """
        with self._call():
            if not isinstance(commit, CommitPosition) or not isinstance(
                commit.position, LogPosition
            ):
                raise TypeError("Pass a CommitPosition")

            position = native.Position(
                uint64(commit.position.term), uint64(commit.position.index)
            )
            result = self._lib.quorumkit_raft_peer_check_applied(
                self._handle,
                native.CommitPosition(_name(commit.group), position),
            )
            if result == native.INVALID:
                raise ValueError("Pass a committed position from this group")

            return self._ready(result)

    def begin_read(self, term: int) -> QuorumRead:
        """Start a fresh round after the caller asks to read.

        A successful start replaces the previous application read.
        Membership reads have their own ticket.
        """
        with self._call():
            read = native.Ticket()
            self._event(
                self._lib.quorumkit_raft_peer_begin_read, uint64(term), read
            )
            return QuorumRead(read.instance, read.number)

    def check_read(self, read: QuorumRead) -> bool:
        """Keep driving the peer on False. True consumes the ticket.

        Read the applied state before processing another event.
        """
        with self._call():
            if not isinstance(read, QuorumRead):
                raise TypeError("Pass the result of begin_read")

            ticket = native.Ticket(uint64(read._instance), uint64(read._number))
            result = self._lib.quorumkit_raft_peer_check_read(
                self._handle, ticket
            )
            return self._ready(result)

    def read_membership(self, term: int) -> MembershipRead:
        """Ask who can vote. This replaces the previous membership read."""
        with self._call():
            read = native.Ticket()
            self._event(
                self._lib.quorumkit_raft_peer_read_membership,
                uint64(term),
                read,
            )
            return MembershipRead(read.instance, read.number)

    def _ready(self, result: int) -> bool:
        if result == native.OK:
            return True
        if result == native.PENDING:
            return False
        if result == native.INVALID:
            raise ValueError("Use a current ticket on the peer that issued it")
        if result == native.NOT_LEADER:
            raise NotLeaderError("The term or voter list changed")
        if result == native.BUSY:
            raise BusyError("Wait for the leadership transfer to finish")
        if result == native.STALE:
            raise StaleMembershipError("Read membership again")
        if result == native.CANCELLED:
            raise WriteCancelledError(
                "The write was cancelled before admission"
            )
        if result == native.UNKNOWN:
            raise OutcomeUnknownError("The Raft request may have committed")

        self._stop()
        raise RuntimeError("Raft stopped while checking a ticket")

    def check_membership(self, read: MembershipRead) -> Membership | None:
        """Keep driving the peer on None. Rechecking returns the same view."""
        with self._call():
            if not isinstance(read, MembershipRead):
                raise TypeError("Pass the result of read_membership")

            ticket = native.Ticket(uint64(read._instance), uint64(read._number))
            view = native.Membership()
            result = self._lib.quorumkit_raft_peer_check_membership(
                self._handle, ticket, view
            )
            if not self._ready(result):
                return None

            return Membership(
                view.group.decode(),
                view.term,
                view.applied,
                view.configuration_index,
                view.voters.copy(),
                view.old_voters.copy(),
                view.target.copy() or None,
            )

    def add_voter(self, learner: str, expected: Membership) -> VoterChange:
        """Catch up the learner and add it through joint consensus (Raft §6)."""
        return self._change(
            self._lib.quorumkit_raft_peer_add_voter, learner, expected
        )

    def remove_voter(self, voter: str, expected: Membership) -> VoterChange:
        """Keep driving until check_change returns the final position."""
        return self._change(
            self._lib.quorumkit_raft_peer_remove_voter, voter, expected
        )

    def _change(
        self, edit: Callable[..., int], peer: str, expected: Membership
    ) -> VoterChange:
        with self._call():
            change = native.Ticket()
            self._event(edit, _guard(expected), _name(peer), change)
            return VoterChange(change.instance, change.number)

    def check_change(self, change: VoterChange) -> CommitPosition | None:
        """Save the position before starting another change.

        Keep driving the peer on None. After a timeout or OutcomeUnknownError,
        read membership on the current leader before acting.
        """
        with self._call():
            if not isinstance(change, VoterChange):
                raise TypeError("Pass the result of add_voter or remove_voter")

            ticket = native.Ticket(
                uint64(change._instance), uint64(change._number)
            )
            commit = native.CommitPosition()
            result = self._lib.quorumkit_raft_peer_check_change(
                self._handle, ticket, commit
            )
            if not self._ready(result):
                return None

            position = commit.position
            return CommitPosition(
                commit.group.decode(),
                LogPosition(position.term, position.index),
            )

    def take_requests(self) -> list[Request]:
        """Take all outgoing calls. Each request owns its packet bytes."""
        with self._call():
            calls, self._outgoing = self._outgoing, []
            return calls

    def receive(self, sender: str, packet: bytes) -> bytes:
        """Deliver a request from an authenticated sender and return the reply."""
        with self._call():
            self._event(
                self._lib.quorumkit_raft_peer_deliver,
                _name(sender),
                Bytes.of(packet, native.MAX_PACKET),
            )

            # Only a complete drain releases the reply to the transport.
            reply = Bytes()
            self._ready(
                self._lib.quorumkit_raft_peer_take_reply(self._handle, reply)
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

    @property
    def latest_snapshot_save(self) -> SnapshotSave | None:
        """Copy the latest attempt without draining, even after a stop."""
        self._check_owner()
        if self._final.stopped:
            return self._saves.latest(self._handle)
        with self._call():
            return self._saves.latest(self._handle)

    def take_snapshot_saves(self) -> SnapshotSaves:
        """Take completed attempts and their drop count once per batch."""
        self._check_owner()
        if self._final.stopped:
            return self._saves.take(self._handle)
        with self._call():
            return self._saves.take(self._handle)

    def share_snapshot_transfers(self, pool: TransferPool) -> None:
        """Attach once per open before sending the first snapshot."""
        self._share(pool, incoming=False)

    def share_snapshot_installs(self, pool: TransferPool) -> None:
        """Attach a separate stage allowance before receiving offers.

        A covered retry uses no slot. Give the incoming transport queue
        and application state their own space.
        """
        self._share(pool, incoming=True)

    def _share(self, pool: TransferPool, *, incoming: bool) -> None:
        with self._call():
            if not isinstance(pool, TransferPool):
                raise TypeError("Pass a TransferPool")
            if self._prepare_restore is None:
                raise ValueError("Open the voter with a snapshot reader")

            # An interruption after C attaches must not skip the hold on
            # the next packet. An unpooled SEND simply returns EMPTY.
            if not incoming:
                self._shared_transfers = True
            status = pool._attach(self._handle, incoming=incoming)
            if status == native.INVALID:
                raise ValueError("Cannot attach transfer pool")
            if status == native.BUSY:
                raise BusyError("Transfer pool busy")
            if status != native.OK:
                self._stop()
                raise RuntimeError("Cannot configure snapshot transfers")

    def pace_snapshot_transfers(self, rate: SnapshotRate) -> None:
        """Set the outbound snapshot rate once per open, across all peers.

        A 68 MiB burst covers the largest packet. Every retry pays again.
        """
        with self._call():
            if self._prepare_restore is None:
                raise ValueError("Open the voter with a snapshot reader")
            if not isinstance(rate, SnapshotRate):
                raise TypeError("Pass a SnapshotRate")

            status = self._lib.quorumkit_raft_peer_pace_snapshot_transfers(
                self._handle,
                uint64(rate.bytes_per_second),
                uint64(rate.burst_bytes),
            )
            if status == native.INVALID:
                raise ValueError("Invalid or repeated snapshot transfer rate")
            if status == native.BUSY:
                raise BusyError("Cannot allocate the snapshot rate limit")
            if status != native.OK:
                self._stop()
                raise RuntimeError("Cannot set the snapshot transfer rate")

    def plan_snapshot(
        self,
        policy: SnapshotPolicy,
        request: SnapshotCheck = SnapshotCheck.ROUTINE,
    ) -> SnapshotPlan:
        """Check one applied prefix without writing or advancing the clock.

        A due plan names the state to freeze after reserving space.
        Check again if another event runs first.
        """
        with self._call():
            if self._prepare_restore is None:
                raise ValueError("Open the voter with a snapshot reader")
            if not isinstance(policy, SnapshotPolicy) or not isinstance(
                request, SnapshotCheck
            ):
                raise TypeError("Pass a SnapshotPolicy and a SnapshotCheck")

            limits = policy._native()
            view = native.Advice()
            status = self._lib.quorumkit_raft_peer_plan_snapshot(
                self._handle, uint64(self._clock()), limits, request.value, view
            )
            if status == native.INVALID:
                raise ValueError("Invalid Raft snapshot policy or clock")
            if status == native.BUSY:
                raise BusyError("Finish the previous Raft write")
            if status != native.OK:
                self._stop()
                raise RuntimeError("Cannot check the Raft log")
            return plan(view)

    def snapshot(self, state: bytes) -> None:
        """Save up to 64 MiB of state through the last applied entry."""
        with self._call():
            if self._prepare_restore is None:
                raise ValueError("Open the voter with a snapshot reader")

            if type(state) is not bytes:
                raise TypeError("Encode the value as bytes")

            # Borrow through the call. An oversized image reaches the
            # owner's refusal counter without allocating a second image.
            image = native.SnapshotBytes(state, len(state))
            limit = native.MAX_SNAPSHOT_BYTES
            if len(state) > limit:
                result = self._lib.quorumkit_raft_peer_snapshot(
                    self._handle, uint64(self._clock()), image
                )
                if result != native.SNAPSHOT_TOO_LARGE:
                    self._stop()
                    raise RuntimeError("Unexpected Raft snapshot limit")
                raise ValueError(
                    f"Snapshot state: {len(state)} bytes, limit {limit}"
                )

            self._event(self._lib.quorumkit_raft_peer_snapshot, image)
