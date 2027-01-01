"""Which image can the worker copy after A closes? Pin one published cut."""

from __future__ import annotations

import errno
import os
import sys
from enum import IntEnum
from threading import Lock
from typing import Self

from quorumkit import _raft_peer as native
from quorumkit._live import BusyError, Peer, _directory
from quorumkit._native import uint64
from quorumkit._raft_progress import LogPosition
from quorumkit._session import Session
from quorumkit._voters import encode_name

if sys.version_info >= (3, 12):
    from typing import override
else:
    from typing_extensions import override


class _Result(IntEnum):
    OK = 0
    UNAVAILABLE = 1
    INVALID = 2
    BUSY = 3
    FULL = 4
    NOT_READY = 5
    EXISTS = 6
    IO_ERROR = 7
    STOPPED = 8


def _check(status: int) -> None:
    if status == _Result.OK:
        return
    if status == _Result.UNAVAILABLE:
        raise NotImplementedError(
            "Build the SDK with QUORUMKIT_BUILD_BACKUP=ON"
        )
    if status == _Result.INVALID:
        raise ValueError("Check the backup job, phase, source and queue limits")
    if status == _Result.BUSY:
        raise BusyError("Another call owns the backup queue or voter")
    if status == _Result.FULL:
        raise OSError(errno.ENOSPC, "Insufficient backup queue or volume space")
    if status == _Result.EXISTS:
        raise FileExistsError("The backup job already exists")
    raise OSError("Cannot complete the local backup job")


class Backup(Session):
    """Reserve a private queue and copy one Raft snapshot.

    Enter the with block and call finish on the worker thread. Call pin
    on the voter thread. Hand the job back after pin returns. The voter
    can close before finish runs. The host checks the enrollment of this
    group instance and keeps each job name unique across restarts.
    """

    def __init__(
        self,
        spool: str | os.PathLike[str],
        *,
        instance: str,
        job: str,
        group: str,
        snapshot_format: str,
        minimum_index: int,
        queue_bytes: int,
        reserve_bytes: int,
    ) -> None:
        lib = native.library()
        super().__init__(lib.quorumkit_raft_export_close)
        self._lib = lib
        self._lease = Lock()
        self._options = native.Export(
            _directory(spool),
            encode_name(instance),
            encode_name(job),
            encode_name(group),
            encode_name(snapshot_format),
            uint64(minimum_index),
            uint64(queue_bytes),
            uint64(reserve_bytes),
        )

    def __enter__(self) -> Self:
        with self._opening(), self._lease:
            _check(
                self._lib.quorumkit_raft_export_reserve(
                    self._options, self._handle
                )
            )
        return self

    def pin(self, voter: Peer) -> LogPosition | None:
        """Select the published image. None ends a job below its minimum."""
        with voter._call():
            # The voter must never wait behind file I/O on the worker.
            if not self._lease.acquire(blocking=False):
                raise BusyError("The worker owns the backup job")
            try:
                if not self._handle:
                    raise RuntimeError("Enter the backup with block first")
                cut = native.Position()
                status = self._lib.quorumkit_raft_peer_pin(
                    voter._handle, self._handle, cut
                )
                if status == _Result.NOT_READY:
                    return None
                if status == _Result.STOPPED:
                    voter._stop()
                    raise RuntimeError(
                        "The voter could not check its published snapshot"
                    )
                _check(status)
                return LogPosition(cut.term, cut.index)
            finally:
                self._lease.release()

    def finish(self) -> None:
        """Sync the image and local ready marker. A remote receipt comes later."""
        with self._call(), self._lease:
            _check(self._lib.quorumkit_raft_export_finish(self._handle))

    @override
    def _stop(self) -> None:
        # A concurrent pin borrows the handle until the native call returns.
        with self._lease:
            super()._stop()
