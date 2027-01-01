"""Alice pays $3 and the front desk loses power. Who remembers the fee?

Open a Simulation, wait_for_leader(), then submit the payment. The next
leader's read_with_quorum() includes Alice's $3. Restart the front desk
and ask it to read_at_least() the position in her reply.

Use Peer for a live voter with a directory and TLS or a custom transport.
See Ongaro's thesis, sections 3.6 and 6.4.
"""

from __future__ import annotations

import copy
import ctypes
from collections.abc import Callable
from dataclasses import dataclass, field
from typing import Generic, Self, TypeVar

from quorumkit import _raft
from quorumkit._backup import Backup
from quorumkit._codec import BYTES, INT64, UTF8, Codec
from quorumkit._live import (
    ApplicationError,
    Applied,
    BusyError,
    CommitPosition,
    Entry,
    Membership,
    MembershipRead,
    NotLeaderError,
    OutcomeUnknownError,
    Peer,
    QuorumRead,
    Request,
    StaleMembershipError,
    Status,
    VoterChange,
    Write,
    WriteCancelledError,
    WriteOutcome,
)
from quorumkit._native import uint64
from quorumkit._raft_progress import (
    ApplicationProgress,
    Diagnostics,
    ImageStep,
    Installations,
    InstallPublication,
    InstallStep,
    LogPosition,
    LogProgress,
    OfferOutcome,
    SaveResult,
    SnapshotAction,
    SnapshotSave,
    SnapshotSaves,
    SnapshotTransfers,
    SuffixDecision,
)
from quorumkit._seed import (
    SeedCheck,
    SeedMode,
    SeedOptions,
    SeedReceipt,
    restore_seed,
)
from quorumkit._simulation import SimulationSession
from quorumkit._simulation import timeout as _timeout
from quorumkit._snapshot_policy import (
    LogSize,
    LogUsage,
    SnapshotCheck,
    SnapshotPlan,
    SnapshotPolicy,
    SnapshotRate,
)
from quorumkit._snapshot_pool import (
    SnapshotGrace,
    SnapshotInterest,
    SnapshotPlace,
    SnapshotPool,
    SnapshotRequest,
    SnapshotSkip,
    SnapshotSkipped,
    SnapshotTicket,
    SnapshotWait,
)
from quorumkit._transfer_pool import TransferPool, TransferUsage
from quorumkit._voters import Voters

__all__ = [
    "BYTES",
    "INT64",
    "UTF8",
    "ApplicationError",
    "ApplicationProgress",
    "Applied",
    "Backup",
    "BusyError",
    "Codec",
    "CommitPosition",
    "CrashedVoter",
    "Diagnostics",
    "Entry",
    "ImageStep",
    "InstallPublication",
    "InstallStep",
    "Installations",
    "Leader",
    "LogPosition",
    "LogProgress",
    "LogSize",
    "LogUsage",
    "Membership",
    "MembershipRead",
    "NotLeaderError",
    "OfferOutcome",
    "OutcomeUnknownError",
    "Peer",
    "Position",
    "QuorumRead",
    "Receipt",
    "Request",
    "SaveResult",
    "SeedCheck",
    "SeedMode",
    "SeedOptions",
    "SeedReceipt",
    "Simulation",
    "SnapshotAction",
    "SnapshotCheck",
    "SnapshotGrace",
    "SnapshotInterest",
    "SnapshotPlace",
    "SnapshotPlan",
    "SnapshotPolicy",
    "SnapshotPool",
    "SnapshotRate",
    "SnapshotRequest",
    "SnapshotSave",
    "SnapshotSaves",
    "SnapshotSkip",
    "SnapshotSkipped",
    "SnapshotTicket",
    "SnapshotTransfers",
    "SnapshotWait",
    "StaleMembershipError",
    "Status",
    "SuffixDecision",
    "TransferPool",
    "TransferUsage",
    "Transition",
    "Voter",
    "VoterChange",
    "Voters",
    "Write",
    "WriteCancelledError",
    "WriteOutcome",
    "restore_seed",
]

S = TypeVar("S")
C = TypeVar("C")
R = TypeVar("R")


@dataclass(frozen=True, slots=True)
class Transition(Generic[S, R]):
    """The state to keep and the result to put in the reply."""

    state: S
    result: R


@dataclass(frozen=True, slots=True)
class Position:
    """One committed command in this simulation. Get it from a Receipt."""

    term: int
    index: int
    _group: int = field(repr=False)

    def _native(self) -> _raft.Position:
        return _raft.Position(
            uint64(self._group), uint64(self.term), uint64(self.index)
        )


@dataclass(frozen=True, slots=True)
class Receipt(Generic[R]):
    """An applied result and a position any voter can read through."""

    result: R
    position: Position


@dataclass(frozen=True, slots=True)
class _Prepared(Generic[S]):
    state: S


class Simulation(SimulationSession, Generic[S, C, R]):
    """Run 1 to 64 Raft voters with in-memory disks and a virtual clock.

    Use a with block on one thread. Each voter starts with its own copy of
    initial. The application takes (state, command) and returns a Transition.
    It must give the same answer on replay. Keep I/O outside the rule. Use
    values that support deepcopy for state and results. Use INT64, UTF8,
    BYTES or a Codec for commands. Set snapshots to a state codec to save
    and restore voters. Repeat the seed and calls to replay the same
    election and packet delays.
    """

    def __init__(
        self,
        *,
        initial: S,
        commands: Codec[C],
        apply: Callable[[S, C], Transition[S, R]],
        voters: int = 3,
        seed: int = 42,
        snapshots: Codec[S] | None = None,
    ) -> None:
        super().__init__(_raft.close)
        if not 1 <= uint64(voters) <= 64:
            raise ValueError("A group needs 1 to 64 voters")

        self._seed = uint64(seed)
        self._commands = commands
        self._snapshots = snapshots
        self._apply = apply
        self._initial = copy.deepcopy(initial)
        self._states = [copy.deepcopy(initial) for _ in range(voters)]

    def __enter__(self) -> Self:
        return self._open(_raft.open_group, len(self._states), self._seed)

    def _command(self, event: _raft.Event) -> Receipt[R] | None:
        peer = event.peer.id
        value = self._commands.decode(event.copy())
        step = self._apply(self._states[peer], value)
        if not isinstance(step, Transition):
            raise TypeError("The application must return a Transition")

        self._states[peer] = step.state
        # The driver has matched the original voter, position and bytes.
        if not event.submitted:
            return None
        entry = event.position
        position = Position(entry.term, entry.index, entry.group)
        return Receipt(copy.deepcopy(step.result), position)

    def _drain(self, reply: _raft.Result) -> tuple[int, Receipt[R] | None]:
        receipt = None
        candidate: _Prepared[S] | None = None
        event = _raft.Event()
        status = _raft.NEEDS_APPLY
        while status == _raft.NEEDS_APPLY:
            if _raft.pending(self._handle, event) != _raft.OK:
                raise RuntimeError("Missing Raft application event")

            peer = event.peer.id
            try:
                if event.kind == _raft.APPLY:
                    answer = self._command(event)
                    if answer is not None:
                        receipt = answer
                elif event.kind == _raft.VALIDATE and self._snapshots:
                    candidate = _Prepared(self._snapshots.decode(event.copy()))
                elif event.kind == _raft.ACTIVATE and candidate is not None:
                    self._states[peer] = candidate.state
                    candidate = None
                else:
                    raise RuntimeError("Unexpected Raft application event")
            except Exception as error:
                raise ApplicationError(
                    f"Voter {peer} failed at index {event.position.index}"
                ) from error

            # The host has copied the bytes. Finish can now release the
            # reply and continue the same wait with its original deadline.
            status = int(_raft.finish(self._handle, event.ticket, reply))
        return status, receipt

    def _run(
        self,
        call: Callable[..., int],
        *args: object,
        reply: _raft.Result | None = None,
    ) -> Receipt[R] | None:
        # Stop on interruption between admission and application. A voter
        # that missed a command can no longer answer a read.
        try:
            status = call(self._handle, *args)
            receipt = None
            if status == _raft.NEEDS_APPLY:
                if reply is None:
                    reply = _raft.Result()
                status, receipt = self._drain(reply)
            if status == _raft.STOPPED:
                raise RuntimeError("Raft stopped. A write may have committed")
            if status == _raft.OK:
                return receipt
        except BaseException:
            self._stop()
            raise

        if status == _raft.INVALID:
            raise ValueError("Invalid Raft voter or position for this group")
        if status == _raft.NOT_LEADER:
            raise NotLeaderError("Wait for a new leader")
        if status == _raft.TIMED_OUT:
            raise TimeoutError("Ran out of virtual time")
        if status == _raft.UNKNOWN:
            raise OutcomeUnknownError("The command may still commit")

        self._stop()
        raise RuntimeError(f"Unexpected Raft status {status}")

    def wait_for_leader(self, *, timeout_ms: int = 10_000) -> Leader[S, C, R]:
        """Wait for a leader to apply its opening entry or raise TimeoutError."""
        with self._call():
            reply = _raft.Result()
            self._run(
                _raft.wait_for_leader,
                _timeout(timeout_ms),
                reply.peer,
                reply=reply,
            )
            return Leader(self, reply.peer)

    @property
    def packets_in_flight(self) -> int:
        """Count queued requests and replies, even after the sender crashes."""
        with self._call():
            packets = ctypes.c_uint64()
            if _raft.in_flight(self._handle, packets) != _raft.OK:
                raise RuntimeError("Could not count packets in flight")

            return packets.value

    def voter(self, number: int) -> Voter[S, C, R]:
        """Find a running voter by number, starting at zero."""
        with self._call():
            peer = _raft.Peer()
            self._run(_raft.voter, uint64(number), peer)
            return Voter(self, peer)


@dataclass(frozen=True, slots=True)
class Voter(Generic[S, C, R]):
    """One running voter. A crash ends this handle's lifetime."""

    _simulation: Simulation[S, C, R]
    _peer: _raft.Peer

    @property
    def number(self) -> int:
        """This voter's number stays the same across restarts."""
        return int(self._peer.id)

    def read_at_least(
        self, position: Position, *, timeout_ms: int = 10_000
    ) -> S:
        """Wait through this position. Later writes can appear too.

        This read makes no quorum check.
        """
        with self._simulation._call():
            self._simulation._run(
                _raft.read_at_least,
                self._peer,
                position._native(),
                _timeout(timeout_ms),
            )
            return copy.deepcopy(self._simulation._states[self.number])

    def save_snapshot(self) -> None:
        """Freeze this voter's state including saved results for retries."""
        group = self._simulation
        with group._call():
            codec = group._snapshots
            if codec is None:
                raise ValueError(
                    "Set a snapshot codec when opening the simulation"
                )

            current = _raft.Peer()
            group._run(_raft.voter, self.number, current)
            if current.generation != self._peer.generation:
                raise ValueError("This voter has restarted")
            state = codec.encode(copy.deepcopy(group._states[self.number]))
            if type(state) is not bytes:
                raise TypeError("Encode the snapshot as bytes")
            if len(state) > 64 * 1024 * 1024:
                raise ValueError("A snapshot can have at most 64 MiB")
            group._run(_raft.save, self._peer, state, len(state))

    def crash(self) -> CrashedVoter[S, C, R]:
        """Cut the power. Use the returned handle to restart on the same disk."""
        with self._simulation._call():
            initial = copy.deepcopy(self._simulation._initial)
            self._simulation._run(_raft.crash, self._peer)
            self._simulation._states[self.number] = initial
            return CrashedVoter(self._simulation, self._peer)


@dataclass(frozen=True, slots=True)
class CrashedVoter(Generic[S, C, R]):
    """The disk of one crashed voter. Restart it once."""

    _simulation: Simulation[S, C, R]
    _peer: _raft.Peer

    def restart(self) -> Voter[S, C, R]:
        """Load the saved state. Wait for later commands with read_at_least."""
        with self._simulation._call():
            reply = _raft.Result()
            self._simulation._run(
                _raft.restart, self._peer, reply.peer, reply=reply
            )
            return Voter(self._simulation, reply.peer)


class Leader(Voter[S, C, R]):
    """A voter that won an election. Each call checks its leadership again."""

    def submit(self, command: C, *, timeout_ms: int = 10_000) -> Receipt[R]:
        """Wait for the leader to apply the command and issue a receipt.

        NotLeaderError means the voter refused the command. After admission,
        a deadline or a change of leader can raise OutcomeUnknownError.
        """
        with self._simulation._call():
            timeout = _timeout(timeout_ms)
            data = self._simulation._commands.encode(command)
            if type(data) is not bytes:
                raise TypeError("Encode the command as bytes")
            if len(data) > 65_536:
                raise ValueError("A command can have at most 65,536 bytes")

            reply = _raft.Result()
            receipt = self._simulation._run(
                _raft.submit,
                self._peer,
                data,
                len(data),
                timeout,
                reply.position,
                reply=reply,
            )
            if receipt is None:
                self._simulation._stop()
                raise RuntimeError("Missing result for a committed command")

            return receipt

    def read_with_quorum(self, *, timeout_ms: int = 10_000) -> S:
        """Check with a fresh majority and return a copy of the current state."""
        with self._simulation._call():
            self._simulation._run(
                _raft.read_with_quorum, self._peer, _timeout(timeout_ms)
            )
            return copy.deepcopy(self._simulation._states[self.number])
