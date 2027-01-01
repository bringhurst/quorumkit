"""Which book can A serve? Check the approved source and A's own reopen."""

import ctypes
import errno
import os
from collections.abc import Callable
from dataclasses import dataclass
from enum import Enum

from quorumkit import _raft_peer as native
from quorumkit._live import (
    ApplicationError,
    BusyError,
    CommitPosition,
    _directory,
)
from quorumkit._native import Bytes, uint64
from quorumkit._raft_progress import LogPosition
from quorumkit._voters import encode_name


@dataclass(frozen=True, slots=True, kw_only=True)
class SeedOptions:
    """The operator's ticket, first voter and local space limits in bytes."""

    workspace: str | os.PathLike[str]
    owner: str
    generation: int
    decision: bytes
    group: str
    local: str
    snapshot_format: str
    workspace_bytes: int
    reserve_bytes: int


class SeedMode(Enum):
    """Create once. Resume only the same recorded import."""

    CREATE = 1
    RESUME = 2


class SeedCheck(Enum):
    """Each check needs a fresh application decoder."""

    SOURCE = "source"
    REOPENED = "reopened"


@dataclass(frozen=True, slots=True)
class SeedReceipt:
    """The old group's cut and the new group's first published image."""

    source: CommitPosition
    target: CommitPosition


def _check(status: int) -> None:
    if status == 0:
        return
    if status == 1:
        raise NotImplementedError(
            "Build the SDK with QUORUMKIT_BUILD_BACKUP=ON"
        )
    if status == 2:
        raise ValueError("Invalid seed request, owner or application format")
    if status == 3:
        raise BusyError("Another owner holds the seed workspace")
    if status == 4:
        raise OSError(errno.ENOSPC, "Insufficient space for the seed")
    raise OSError("Inspect the recovery decision and store before resuming")


def _copy(cut: native.CommitPosition) -> CommitPosition:
    position = LogPosition(cut.position.term, cut.position.index)
    return CommitPosition(str(cut.group, "utf-8"), position)


def restore_seed(
    options: SeedOptions,
    mode: SeedMode,
    verify: Callable[[SeedCheck, bytes], bool],
) -> SeedReceipt:
    """Build one isolated native voter after fencing the old group.

    Check the application and saved results on each call. Return True to
    continue. An exception stops the import. After publication reopen
    workspace/seed. Keep clients and effects off through both learner
    promotions, failover and application reconciliation.
    """
    if not isinstance(mode, SeedMode) or not callable(verify):
        raise TypeError("Pass a seed mode and an application verifier")
    decision = Bytes.of(options.decision, 64)
    if len(options.decision) != 64:
        raise ValueError("Expected a 64-byte decision ticket")

    request = native.Seed(
        _directory(options.workspace),
        encode_name(options.owner),
        uint64(options.generation),
        decision,
        encode_name(options.group),
        encode_name(options.local),
        encode_name(options.snapshot_format),
        uint64(options.workspace_bytes),
        uint64(options.reserve_bytes),
    )
    lib = native.library()
    handle = ctypes.c_void_p()
    state = Bytes()
    try:
        _check(lib.quorumkit_raft_seed_open(request, handle, state))
        if verify(SeedCheck.SOURCE, state.copy()) is not True:
            raise ApplicationError("Application refused the recovery source")

        _check(lib.quorumkit_raft_seed_reopen(handle, mode.value, state))
        if verify(SeedCheck.REOPENED, state.copy()) is not True:
            raise ApplicationError("Application refused the reopened seed")

        # Both group names belong to the handle until close.
        result = native.SeedReceipt()
        _check(lib.quorumkit_raft_seed_publish(handle, result))
        return SeedReceipt(_copy(result.source), _copy(result.target))
    finally:
        if handle:
            lib.quorumkit_raft_seed_close(handle)
