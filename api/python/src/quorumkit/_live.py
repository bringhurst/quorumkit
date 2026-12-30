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
from quorumkit._voters import encode_name as _name


class NotLeaderError(RuntimeError):
    """This voter refused the call. Find the current leader."""


class BusyError(RuntimeError):
    """Earlier entries or a voter change still need to finish."""


class StaleMembershipError(RuntimeError):
    """Read membership on the current leader and check the approval again."""


class OutcomeUnknownError(RuntimeError):
    """The leader took the request. It may still commit. Check before retrying."""


class ApplicationError(RuntimeError):
    """An application callback failed. The local driver has stopped."""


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


class Peer(Session):
    """Drive one durable voter in a with block on one thread.

    Pass bootstrap for a new voter or join_as_learner=True for a new
    learner. Omit both to recover the directory. Start the application
    from its initial state before opening. Apply entries in order and
    restore snapshots through their last included position.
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
        join_as_learner: bool = False,
        clock_ms: Callable[[], int] = _now,
    ) -> None:
        lib = native.library()
        super().__init__(lib.quorumkit_raft_peer_close)
        self._lib = lib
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
        self._restore = restore
        self._clock = clock_ms
        self._outgoing: list[Request] = []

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
            args = (self._group, self._local, self._directory)
            now = uint64(self._clock())
            if self._learner:
                status = self._lib.quorumkit_raft_peer_join_as_learner(
                    *args, now, self._handle
                )
            elif self._voters is None:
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
                f"Cannot apply log index {position.index} in {self._group.decode()}"
            ) from error

        # A failed or interrupted callback leaves the previous position
        # available after the native handle closes.
        self._last_update = position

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
            if result not in (
                native.OK,
                native.INVALID,
                native.NOT_LEADER,
                native.BUSY,
                native.STALE,
            ):
                raise RuntimeError("Raft stopped. A request may have committed")

            self._drain()
        except BaseException:
            # Never release a reply after a failed or interrupted apply.
            self._stop()
            raise

        if result == native.INVALID:
            raise ValueError("Invalid Raft event, route or time")
        if result == native.NOT_LEADER:
            raise NotLeaderError("Wait for a ready leader")
        if result == native.BUSY:
            raise BusyError("Finish earlier Raft work first")
        if result == native.STALE:
            raise StaleMembershipError("Read membership again")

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
        if result == native.UNKNOWN:
            raise OutcomeUnknownError("The voter change may have committed")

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
