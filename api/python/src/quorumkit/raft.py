"""Ada pays $3 and the leader dies. What will the next cashier count?

Open a Simulation, wait_for_leader(), then submit the sale. The next
leader's read_with_quorum() includes Ada's $3. Restart the first cashier
and ask it to read_at_least() the position on her receipt.

Use Peer for a live voter with a directory and TLS or a custom transport.
See Ongaro's thesis, sections 3.6 and 6.4.
"""

from __future__ import annotations

import copy
from collections.abc import Callable
from dataclasses import dataclass, field
from typing import Generic, Self, TypeVar

from quorumkit import _raft
from quorumkit._codec import BYTES, INT64, UTF8, Codec
from quorumkit._live import (
    ApplicationError,
    BusyError,
    Entry,
    LogPosition,
    Membership,
    MembershipRead,
    NotLeaderError,
    OutcomeUnknownError,
    Peer,
    Request,
    StaleMembershipError,
    Status,
    VoterChange,
    VoterReceipt,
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
    "BusyError",
    "Codec",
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
    "Receipt",
    "Request",
    "Simulation",
    "StaleMembershipError",
    "Status",
    "Transition",
    "Voter",
    "VoterChange",
    "VoterReceipt",
    "Voters",
]

S = TypeVar("S")
C = TypeVar("C")
R = TypeVar("R")


@dataclass(frozen=True, slots=True)
class Transition(Generic[S, R]):
    """The state to keep and the result to put on this customer's receipt."""

    state: S
    result: R


@dataclass(frozen=True, slots=True)
class Position:
    """One committed order in this simulation. Get it from a Receipt."""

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
        self, order: tuple[_raft.Peer, _raft.Position] | None
    ) -> Receipt[R] | None:
        # Several voters can apply the same order in a single call. A
        # late order can also arrive just ahead of this customer's sale.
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
                if order is not None and command.matches(*order):
                    entry = command.position
                    position = Position(entry.term, entry.index, entry.group)
                    receipt = Receipt(copy.deepcopy(step.result), position)
            except Exception as error:
                raise ApplicationError(
                    f"Voter {peer} could not apply the order"
                ) from error

    def _run(
        self,
        call: Callable[..., int],
        *args: object,
        order: tuple[_raft.Peer, _raft.Position] | None = None,
    ) -> Receipt[R] | None:
        # Stop on interruption between admission and application. A voter
        # that missed a command can no longer answer a read.
        try:
            status = call(self._handle, *args)
            if status == _raft.STOPPED:
                raise RuntimeError("Raft stopped. An order may have committed")
            if status == _raft.NEEDS_APPLY:
                raise RuntimeError("Missed a committed Raft command")

            receipt = self._drain(order if status == _raft.OK else None)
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
            raise OutcomeUnknownError("The order may still commit")

        self._stop()
        raise RuntimeError(f"Unexpected Raft status {status}")

    def wait_for_leader(self, *, timeout_ms: int = 10_000) -> Leader[S, C, R]:
        """Wait for a leader to apply its opening entry or raise TimeoutError."""
        with self._call():
            peer = _raft.Peer()
            self._run(_raft.wait_for_leader, _timeout(timeout_ms), peer)
            return Leader(self, peer)

    def voter(self, number: int) -> Voter[S, C, R]:
        """Find a running voter by number, starting at zero."""
        with self._call():
            peer = _raft.Peer()
            self._run(_raft.voter, uint64(number), peer)
            return Voter(self, peer)


@dataclass(frozen=True, slots=True)
class Voter(Generic[S, C, R]):
    """One running cashier. A crash ends this handle's lifetime."""

    _shop: Simulation[S, C, R]
    _peer: _raft.Peer

    @property
    def number(self) -> int:
        """This voter's number stays the same across restarts."""
        return int(self._peer.id)

    def read_at_least(
        self, position: Position, *, timeout_ms: int = 10_000
    ) -> S:
        """Wait through this order without a quorum check. Later sales may appear."""
        with self._shop._call():
            self._shop._run(
                _raft.read_at_least,
                self._peer,
                position._native(),
                _timeout(timeout_ms),
            )
            return copy.deepcopy(self._shop._states[self.number])

    def crash(self) -> CrashedVoter[S, C, R]:
        """Cut the power. Use the returned handle to restart on the same disk."""
        with self._shop._call():
            initial = copy.deepcopy(self._shop._initial)
            self._shop._run(_raft.crash, self._peer)
            self._shop._states[self.number] = initial
            return CrashedVoter(self._shop, self._peer)


@dataclass(frozen=True, slots=True)
class CrashedVoter(Generic[S, C, R]):
    """The disk of one crashed voter. Restart it once."""

    _shop: Simulation[S, C, R]
    _peer: _raft.Peer

    def restart(self) -> Voter[S, C, R]:
        """Replay from the initial state. Use read_at_least to wait for a sale."""
        with self._shop._call():
            peer = _raft.Peer()
            self._shop._run(_raft.restart, self._peer, peer)
            return Voter(self._shop, peer)


class Leader(Voter[S, C, R]):
    """A voter that won an election. Each call checks its leadership again."""

    def submit(self, command: C, *, timeout_ms: int = 10_000) -> Receipt[R]:
        """Wait for an applied receipt. Never retry an unknown sale here.

        NotLeaderError means the voter refused the order. After admission,
        a deadline or a change of leader can raise OutcomeUnknownError.
        """
        with self._shop._call():
            timeout = _timeout(timeout_ms)
            data = self._shop._commands.encode(command)
            if type(data) is not bytes:
                raise TypeError("Encode the command as bytes")
            if len(data) > 65_536:
                raise ValueError("A command can have at most 65,536 bytes")

            position = _raft.Position()
            receipt = self._shop._run(
                _raft.submit,
                self._peer,
                data,
                len(data),
                timeout,
                position,
                order=(self._peer, position),
            )
            if receipt is None:
                self._shop._stop()
                raise RuntimeError("Missing result for a committed order")

            return receipt

    def read_with_quorum(self, *, timeout_ms: int = 10_000) -> S:
        """Check with a fresh majority and return a copy of the current state."""
        with self._shop._call():
            self._shop._run(
                _raft.read_with_quorum, self._peer, _timeout(timeout_ms)
            )
            return copy.deepcopy(self._shop._states[self.number])
