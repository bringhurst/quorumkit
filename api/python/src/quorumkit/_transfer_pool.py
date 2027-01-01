"""How long does a packet hold the ferry's place in the send queue?

Attach one pool to several voters. Each native call keeps its slot through
completion. The Python request can keep a second reference after a timeout.
"""

from __future__ import annotations

import ctypes
import sys
from dataclasses import dataclass
from threading import Lock
from typing import Self
from weakref import finalize

from quorumkit import _raft_peer as native
from quorumkit._native import uint64
from quorumkit._session import Session

if sys.version_info >= (3, 12):
    from typing import override
else:
    from typing_extensions import override


def _word(value: int) -> int:
    if uint64(value) >= 1 << 32:
        raise OverflowError("Value does not fit in an unsigned 32-bit field")
    return value


@dataclass(frozen=True, slots=True)
class TransferUsage:
    """Current jobs, charged bytes and waiting voters on one pool.

    Each peak starts at pool creation. Count each reservation once,
    including any packet still owned by the transport after a timeout.
    """

    jobs: int
    bytes: int
    peak_jobs: int
    peak_bytes: int
    waiting: int


class TransferPool(Session):
    """Share snapshot capacity across voters in one process.

    Use separate pools for outgoing packets and incoming stages. The first
    attachment chooses the direction for all voters using this allowance.

    Count one image and packet_copies whole packets per job. Include the
    native packet and Python's copy. Set turn_ms above the heartbeat period.
    Use shared_ticks only for voters on the same virtual millisecond clock.
    Close after the last reading. The voters keep their own references.
    """

    def __init__(
        self,
        *,
        jobs: int,
        memory_bytes: int,
        packet_copies: int,
        turn_ms: int,
        shared_ticks: bool = False,
    ) -> None:
        self._lib = native.library()
        super().__init__(self._lib.quorumkit_raft_transfer_pool_close)
        self._lease = Lock()
        if type(shared_ticks) is not bool:
            raise TypeError("Pass True or False for shared_ticks")

        self._limits = native.TransferLimits(
            _word(jobs),
            uint64(memory_bytes),
            _word(packet_copies),
            _word(turn_ms),
            shared_ticks,
        )

    def __enter__(self) -> Self:
        with self._opening(), self._lease:
            status = self._lib.quorumkit_raft_transfer_pool_open(
                self._limits, self._handle
            )
            if status == native.BUSY:
                raise MemoryError("Cannot allocate transfer pool")
            if status != native.OK:
                raise ValueError("Invalid transfer pool limits")
        return self

    @override
    def _stop(self) -> None:
        with self._lease:
            super()._stop()

    @property
    def usage(self) -> TransferUsage | None:
        """Sample on the opening thread. A racing change can hide a sample."""
        # Only this thread can close the handle. Reading needs no lock
        # shared with the voters that attach to the pool.
        with self._call():
            sample = native.TransferUsage()
            status = self._lib.quorumkit_raft_transfer_pool_read(
                self._handle, sample
            )
            if status == native.EMPTY:
                return None
            if status != native.OK:
                raise RuntimeError("Cannot read transfer pool")

            return TransferUsage(
                sample.jobs,
                sample.bytes,
                sample.peak_jobs,
                sample.peak_bytes,
                sample.waiting,
            )

    def _attach(self, peer: ctypes.c_void_p, *, incoming: bool) -> int:
        # Borrow only for attachment. Never wait on another voter or
        # keep the pool lock through any packet or disk operation.
        if not self._lease.acquire(blocking=False):
            return native.BUSY
        try:
            if not self._handle:
                raise RuntimeError("Use an open transfer pool")
            attach = (
                self._lib.quorumkit_raft_peer_share_snapshot_installs
                if incoming
                else self._lib.quorumkit_raft_peer_share_snapshot_transfers
            )
            return int(attach(peer, self._handle))
        finally:
            self._lease.release()


class Hold:
    """A copied request shares this hold until its last owner drops it."""

    @override
    def __getstate__(self) -> None:
        raise TypeError("Cannot serialize a live transfer hold")

    @classmethod
    def take(cls, peer: ctypes.c_void_p, ticket: native.Ticket) -> Hold | None:
        lib = native.library()
        hold = cls()
        handle = ctypes.c_void_p()
        # Register before the call. An interruption can arrive after C
        # fills the pointer. Closing a null handle is safe on refusal.
        finalize(hold, lib.quorumkit_raft_transfer_hold_close, handle)
        status = lib.quorumkit_raft_peer_hold_transfer(peer, ticket, handle)
        if status == native.EMPTY:
            return None
        if status != native.OK:
            raise RuntimeError("Cannot keep snapshot packet credit")
        return hold
