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
from quorumkit._codec import BYTES, INT64, UTF8, Codec
from quorumkit._live import (
    ApplicationError,
    ApplicationProgress,
    Applied,
    BusyError,
    CommitPosition,
    Entry,
    LogPosition,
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
from quorumkit._simulation import SimulationSession
from quorumkit._simulation import timeout as _timeout
from quorumkit._voters import Voters

__all__ = [
    "BYTES",
    "INT64",
    "UTF8",
    "ApplicationError",
    "ApplicationProgress",
    "Applied",
    "BusyError",
    "Codec",
    "CommitPosition",
    "CrashedVoter",
    "Entry",
    "Leader",
    "LogPosition",
    "Membership",
    "MembershipRead",
    "NotLeaderError",
    "OutcomeUnknownError",
    "Peer",
    "Position",
    "QuorumRead",
    "Receipt",
    "Request",
    "Simulation",
    "StaleMembershipError",
    "Status",
    "Transition",
    "Voter",
    "VoterChange",
    "Voters",
    "Write",
    "WriteCancelledError",
    "WriteOutcome",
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


class Simulation(SimulationSession, Generic[S, C, R]):
    """Run 1 to 64 Raft voters with in-memory disks and a virtual clock.

    Use a with block on one thread. Each voter starts with its own copy of
    initial. The application takes (state, command) and returns a Transition.
    It must give the same answer on replay. Keep I/O outside the rule. Use
    values that support deepcopy for state and results. Use INT64, UTF8,
    BYTES or a Codec for commands. Repeat the seed and calls to replay the
    same election and packet delays.
    """

    def __init__(
        self,
        *,
        initial: S,
        commands: Codec[C],
        apply: Callable[[S, C], Transition[S, R]],
        voters: int = 3,
        seed: int = 42,
    ) -> None:
        super().__init__(_raft.close)
        if not 1 <= uint64(voters) <= 64:
            raise ValueError("A group needs 1 to 64 voters")

        self._seed = uint64(seed)
        self._commands = commands
        self._apply = apply
        self._initial = copy.deepcopy(initial)
        self._states = [copy.deepcopy(initial) for _ in range(voters)]

    def __enter__(self) -> Self:
        return self._open(_raft.open_group, len(self._states), self._seed)

    def _drain(
        self, target: tuple[_raft.Peer, _raft.Position] | None
    ) -> Receipt[R] | None:
        # One call can deliver Alice's late payment and Bob's new one to
        # several voters. Match both the peer and position on Bob's receipt.
        receipt = None
        command = _raft.Command()
        while True:
            status = _raft.next_command(self._handle, command)
            if status == _raft.EMPTY:
                return receipt
            if status != _raft.OK:
                raise RuntimeError("Could not read the next Raft command")

            peer = command.peer.id
            try:
                value = self._commands.decode(command.copy())
                step = self._apply(self._states[peer], value)
                if not isinstance(step, Transition):
                    raise TypeError("The application must return a Transition")

                self._states[peer] = step.state
                if target is not None and command.matches(*target):
                    entry = command.position
                    position = Position(entry.term, entry.index, entry.group)
                    receipt = Receipt(copy.deepcopy(step.result), position)
            except Exception as error:
                raise ApplicationError(
                    f"Voter {peer} could not apply the command"
                ) from error

    def _run(
        self,
        call: Callable[..., int],
        *args: object,
        target: tuple[_raft.Peer, _raft.Position] | None = None,
    ) -> Receipt[R] | None:
        # Stop on interruption between admission and application. A voter
        # that missed a command can no longer answer a read.
        try:
            status = call(self._handle, *args)
            if status == _raft.STOPPED:
                raise RuntimeError("Raft stopped. A write may have committed")
            if status == _raft.NEEDS_APPLY:
                raise RuntimeError("Missed a committed Raft command")

            receipt = self._drain(target if status == _raft.OK else None)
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
            peer = _raft.Peer()
            self._run(_raft.wait_for_leader, _timeout(timeout_ms), peer)
            return Leader(self, peer)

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
        """Replay from the initial state. Wait for a position with read_at_least."""
        with self._simulation._call():
            peer = _raft.Peer()
            self._simulation._run(_raft.restart, self._peer, peer)
            return Voter(self._simulation, peer)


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

            position = _raft.Position()
            receipt = self._simulation._run(
                _raft.submit,
                self._peer,
                data,
                len(data),
                timeout,
                position,
                target=(self._peer, position),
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
