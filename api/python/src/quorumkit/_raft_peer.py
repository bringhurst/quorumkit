"""How long can a transport keep a request?

Copy the destination, ticket and packet before the next driver event.
See quorumkit/raft/peer.h. Only live voters need the extra library.
"""

import ctypes
from functools import cache

from quorumkit._native import Bytes, sibling

OK = 0
EMPTY = 1
INVALID = 2
NOT_LEADER = 3
UNAVAILABLE = 6
CONFIG = 7
LISTEN = 8
BUSY = 9
STALE = 10
PENDING = 11
UNKNOWN = 12
CANCELLED = 13
SNAPSHOT_TOO_LARGE = 14

APPLY = 0
RESTORE = 1
SEND = 2
PREPARE_IMAGE = 3

MAX_COMMAND = 64 * 1024 * 1024
MAX_SNAPSHOT_BYTES = 64 * 1024 * 1024
MAX_PACKET = 68 * 1024 * 1024

_word = ctypes.c_uint64
_handle = ctypes.c_void_p
_name = ctypes.c_char_p


class Ticket(ctypes.Structure):
    _fields_ = [("instance", _word), ("number", _word)]


class Position(ctypes.Structure):
    _fields_ = [("term", _word), ("index", _word)]


class Names(ctypes.Structure):
    _fields_ = [("names", ctypes.POINTER(_name)), ("count", ctypes.c_size_t)]

    def copy(self) -> tuple[str, ...]:
        return tuple(str(self.names[i], "utf-8") for i in range(self.count))


BOOTSTRAP = 1
JOIN_AS_LEARNER = 2
REOPEN = 3


class Options(ctypes.Structure):
    _fields_ = [
        ("group", _name),
        ("local", _name),
        ("directory", _name),
        ("start", ctypes.c_int),
        ("voters", Names),
        ("snapshot_format", _name),
    ]


class Export(ctypes.Structure):
    _fields_ = [
        ("spool", _name),
        ("instance", _name),
        ("job", _name),
        ("group", _name),
        ("snapshot_format", _name),
        ("minimum_index", _word),
        ("queue_bytes", _word),
        ("reserve_bytes", _word),
    ]


class Seed(ctypes.Structure):
    _fields_ = [
        ("workspace", _name),
        ("owner", _name),
        ("generation", _word),
        ("decision", Bytes),
        ("group", _name),
        ("local", _name),
        ("snapshot_format", _name),
        ("workspace_bytes", _word),
        ("reserve_bytes", _word),
    ]


class Membership(ctypes.Structure):
    _fields_ = [
        ("group", _name),
        ("term", _word),
        ("applied", _word),
        ("configuration_index", _word),
        ("voters", Names),
        ("old_voters", Names),
        ("target", Names),
    ]


class CommitPosition(ctypes.Structure):
    _fields_ = [("group", _name), ("position", Position)]


class SeedReceipt(ctypes.Structure):
    _fields_ = [("source", CommitPosition), ("target", CommitPosition)]


class Effect(ctypes.Structure):
    _fields_ = [
        ("kind", ctypes.c_int),
        ("data", Bytes),
        ("position", Position),
        ("destination", _name),
        ("ticket", Ticket),
    ]


class Threshold(ctypes.Structure):
    _fields_ = [("enabled", ctypes.c_bool), ("value", _word)]


class Policy(ctypes.Structure):
    _fields_ = [
        ("max_log_entries", Threshold),
        ("max_log_bytes", Threshold),
        ("max_age_ms", Threshold),
        ("min_gap", _word),
    ]


class TransferUsage(ctypes.Structure):
    _fields_ = [
        ("jobs", _word),
        ("bytes", _word),
        ("peak_jobs", _word),
        ("peak_bytes", _word),
        ("waiting", _word),
    ]


class TransferLimits(ctypes.Structure):
    _fields_ = [
        ("jobs", ctypes.c_uint32),
        ("memory_bytes", _word),
        ("packet_copies", ctypes.c_uint32),
        ("turn_ms", ctypes.c_uint32),
        ("shared_ticks", ctypes.c_bool),
    ]


class CaptureLimits(ctypes.Structure):
    _fields_ = [
        ("jobs", ctypes.c_uint32),
        ("memory_bytes", _word),
        ("staging_bytes", _word),
        ("reserve_bytes", _word),
        ("bytes_per_second", _word),
        ("burst_bytes", _word),
    ]


class CaptureGrace(ctypes.Structure):
    _fields_ = [("max_delay_ms", _word), ("max_log_bytes", _word)]


class CaptureRequest(ctypes.Structure):
    _fields_ = [
        ("policy", Policy),
        ("check", ctypes.c_uint8),
        ("max_state_bytes", _word),
        ("host_bytes", _word),
        ("growth_bytes", _word),
        ("block_bytes", _word),
        ("minimum", _word),
        ("deadline_ms", _word),
        ("has_free_bytes", ctypes.c_bool),
        ("free_bytes", _word),
        ("has_pool_ms", ctypes.c_bool),
        ("pool_ms", _word),
        ("has_grace", ctypes.c_bool),
        ("grace", CaptureGrace),
    ]


class CaptureWait(ctypes.Structure):
    _fields_ = [("instance", _word), ("target", _word)]


class CaptureInterest(ctypes.Structure):
    _fields_ = [
        ("place", ctypes.c_uint8),
        ("base", Position),
        ("wanted", _word),
        ("wait", CaptureWait),
    ]


class _CaptureTicket(ctypes.c_void_p):
    # Keep a view of the result field. Plain c_void_p reads as an int.
    pass


class CaptureAdmission(ctypes.Structure):
    _fields_ = [
        ("outcome", ctypes.c_uint8),
        ("trigger", ctypes.c_uint8),
        ("index", _word),
        ("retry_ms", _word),
        ("ticket", _CaptureTicket),
    ]


class Decision(ctypes.Structure):
    _fields_ = [("action", ctypes.c_uint8), ("deadline_ms", _word)]


class Advice(ctypes.Structure):
    _fields_ = [
        ("decision", Decision),
        ("snapshot", Position),
        ("tip", Position),
        ("applied", _word),
        ("applied_bytes", _word),
        ("waiting_bytes", _word),
        ("latest_change", _word),
        ("oldest_ms", _word),
        ("has_bytes", ctypes.c_bool),
        ("has_oldest", ctypes.c_bool),
    ]


class SnapshotBytes(ctypes.Structure):
    # Only the input uses c_char_p to borrow immutable Python bytes.
    # The native reader uses size, including bytes after the first zero.
    _fields_ = [("data", ctypes.c_char_p), ("size", ctypes.c_size_t)]


class SnapshotSave(ctypes.Structure):
    _fields_ = [
        ("result", ctypes.c_uint8),
        ("trigger", ctypes.c_uint8),
        ("cut", Position),
        ("owner_ms", _word),
        ("state_bytes", _word),
        ("image_bytes", _word),
        ("elapsed_ns", _word),
        ("encode_ns", _word),
        ("publish_ns", _word),
    ]


class SnapshotSaves(ctypes.Structure):
    _fields_ = [
        ("count", ctypes.c_size_t),
        ("dropped", _word),
        ("records", SnapshotSave * 16),
    ]


class SnapshotTransfers(ctypes.Structure):
    _fields_ = [
        ("encoded", _word),
        ("request_bytes", _word),
        ("peak_request_bytes", _word),
        ("retries", _word),
        ("retry_bytes", _word),
        ("outstanding", _word),
        ("replies", _word),
        ("no_reply", _word),
        ("paced", _word),
        ("saturated", ctypes.c_bool),
        ("latest", Position),
    ]


class Installations(ctypes.Structure):
    _fields_ = [
        ("offers", _word),
        ("image_bytes", _word),
        ("refused", _word),
        ("covered", _word),
        ("validated", _word),
        ("published", _word),
        ("ready", _word),
        ("activated", _word),
        ("reopened", _word),
        ("latest", Position),
        ("outcome", ctypes.c_uint8),
        ("publication", ctypes.c_uint8),
        ("suffix", ctypes.c_uint8),
        ("through", ctypes.c_uint8),
        ("cut", Position),
        ("first_index", _word),
    ]


class LogProgress(ctypes.Structure):
    _fields_ = [
        ("snapshot", Position),
        ("tip", Position),
        ("first_index", _word),
        ("committed", _word),
        ("applied", _word),
    ]


class Diagnostics(ctypes.Structure):
    _fields_ = [
        ("stopped", ctypes.c_bool),
        ("needs_drain", ctypes.c_bool),
        ("has_log", ctypes.c_bool),
        ("image_step", ctypes.c_uint8),
        ("log", LogProgress),
        ("image", Position),
        ("last_restore", Position),
        ("last_update", Position),
    ]


class View(ctypes.Structure):
    _fields_ = [
        ("term", _word),
        ("committed", _word),
        ("applied", _word),
        ("deadline_ms", _word),
        ("leader_ready", ctypes.c_bool),
    ]


@cache
def library() -> ctypes.CDLL:
    try:
        lib = sibling("raft_peer")
    except OSError as error:
        raise ImportError(
            "Install the SDK with QUORUMKIT_BUILD_RAFT_PEER=ON"
        ) from error

    lib.quorumkit_raft_peer_open.argtypes = [
        ctypes.POINTER(Options),
        _word,
        ctypes.POINTER(_handle),
    ]

    lib.quorumkit_raft_peer_retire.argtypes = [
        _name,
        _name,
        ctypes.POINTER(Membership),
    ]
    lib.quorumkit_raft_peer_close.argtypes = [_handle]
    lib.quorumkit_raft_peer_close.restype = None

    lib.quorumkit_raft_export_reserve.argtypes = [
        ctypes.POINTER(Export),
        ctypes.POINTER(_handle),
    ]
    lib.quorumkit_raft_peer_pin.argtypes = [
        _handle,
        _handle,
        ctypes.POINTER(Position),
    ]
    lib.quorumkit_raft_export_finish.argtypes = [_handle]
    lib.quorumkit_raft_export_close.argtypes = [_handle]
    lib.quorumkit_raft_export_close.restype = None

    lib.quorumkit_raft_seed_open.argtypes = [
        ctypes.POINTER(Seed),
        ctypes.POINTER(_handle),
        ctypes.POINTER(Bytes),
    ]
    lib.quorumkit_raft_seed_reopen.argtypes = [
        _handle,
        ctypes.c_int,
        ctypes.POINTER(Bytes),
    ]
    lib.quorumkit_raft_seed_publish.argtypes = [
        _handle,
        ctypes.POINTER(SeedReceipt),
    ]
    lib.quorumkit_raft_seed_close.argtypes = [_handle]
    lib.quorumkit_raft_seed_close.restype = None

    # All other calls return a status with the default C int width.
    lib.quorumkit_raft_peer_next.argtypes = [_handle, ctypes.POINTER(Effect)]
    lib.quorumkit_raft_peer_prepared.argtypes = [_handle, Ticket]
    lib.quorumkit_raft_peer_latest_save.argtypes = [
        _handle,
        ctypes.POINTER(SnapshotSave),
    ]
    lib.quorumkit_raft_peer_take_saves.argtypes = [
        _handle,
        ctypes.POINTER(SnapshotSaves),
    ]
    lib.quorumkit_raft_peer_inspect.argtypes = [_handle, ctypes.POINTER(View)]
    lib.quorumkit_raft_peer_snapshot_transfers.argtypes = [
        _handle,
        ctypes.POINTER(SnapshotTransfers),
    ]
    lib.quorumkit_raft_peer_installations.argtypes = [
        _handle,
        ctypes.POINTER(Installations),
    ]
    lib.quorumkit_raft_peer_diagnostics.argtypes = [
        _handle,
        ctypes.POINTER(Diagnostics),
    ]
    lib.quorumkit_raft_peer_leadership.argtypes = [
        _handle,
        ctypes.POINTER(_name),
        ctypes.POINTER(ctypes.c_bool),
    ]
    lib.quorumkit_raft_peer_transfer.argtypes = [_handle, _word, _word, _name]
    lib.quorumkit_raft_peer_connect.argtypes = [_handle, _name, ctypes.c_uint32]
    lib.quorumkit_raft_peer_wait.argtypes = [_handle, _word, ctypes.c_uint32]
    lib.quorumkit_raft_peer_step.argtypes = [_handle, _word]
    lib.quorumkit_raft_peer_tick.argtypes = [_handle, _word]
    lib.quorumkit_raft_peer_submit.argtypes = [
        _handle,
        _word,
        _word,
        Bytes,
        ctypes.POINTER(Position),
    ]

    lib.quorumkit_raft_peer_queue_write.argtypes = [
        _handle,
        _word,
        _word,
        Bytes,
        ctypes.POINTER(_handle),
    ]
    lib.quorumkit_raft_peer_start_write.argtypes = [
        _handle,
        _word,
        _handle,
        ctypes.POINTER(Position),
    ]
    lib.quorumkit_raft_peer_check_write.argtypes = [
        _handle,
        _word,
        _handle,
        ctypes.POINTER(CommitPosition),
    ]
    lib.quorumkit_raft_write_cancel.argtypes = [_handle]
    lib.quorumkit_raft_write_close.argtypes = [_handle]
    lib.quorumkit_raft_write_close.restype = None

    # Reads and changes have distinct Python types. Each native ticket
    # carries the instance and attempt number by value.
    lib.quorumkit_raft_peer_begin_read.argtypes = [
        _handle,
        _word,
        _word,
        ctypes.POINTER(Ticket),
    ]
    lib.quorumkit_raft_peer_check_read.argtypes = [_handle, Ticket]
    lib.quorumkit_raft_peer_check_applied.argtypes = [_handle, CommitPosition]
    lib.quorumkit_raft_peer_read_membership.argtypes = (
        lib.quorumkit_raft_peer_begin_read.argtypes
    )
    lib.quorumkit_raft_peer_check_membership.argtypes = [
        _handle,
        Ticket,
        ctypes.POINTER(Membership),
    ]

    lib.quorumkit_raft_peer_add_voter.argtypes = [
        _handle,
        _word,
        ctypes.POINTER(Membership),
        _name,
        ctypes.POINTER(Ticket),
    ]
    lib.quorumkit_raft_peer_remove_voter.argtypes = (
        lib.quorumkit_raft_peer_add_voter.argtypes
    )

    lib.quorumkit_raft_peer_check_change.argtypes = [
        _handle,
        Ticket,
        ctypes.POINTER(CommitPosition),
    ]

    lib.quorumkit_raft_peer_deliver.argtypes = [_handle, _word, _name, Bytes]
    lib.quorumkit_raft_peer_take_reply.argtypes = [
        _handle,
        ctypes.POINTER(Bytes),
    ]
    lib.quorumkit_raft_peer_complete.argtypes = [
        _handle,
        _word,
        _name,
        Ticket,
        Bytes,
    ]
    lib.quorumkit_raft_transfer_pool_open.argtypes = [
        ctypes.POINTER(TransferLimits),
        ctypes.POINTER(_handle),
    ]
    lib.quorumkit_raft_transfer_pool_read.argtypes = [
        _handle,
        ctypes.POINTER(TransferUsage),
    ]
    lib.quorumkit_raft_transfer_pool_close.argtypes = [_handle]
    lib.quorumkit_raft_transfer_pool_close.restype = None
    lib.quorumkit_raft_peer_share_snapshot_installs.argtypes = [
        _handle,
        _handle,
    ]
    lib.quorumkit_raft_peer_share_snapshot_transfers.argtypes = [
        _handle,
        _handle,
    ]
    lib.quorumkit_raft_peer_hold_transfer.argtypes = [
        _handle,
        Ticket,
        ctypes.POINTER(_handle),
    ]
    lib.quorumkit_raft_transfer_hold_close.argtypes = [_handle]
    lib.quorumkit_raft_transfer_hold_close.restype = None
    lib.quorumkit_raft_peer_pace_snapshot_transfers.argtypes = [
        _handle,
        _word,
        _word,
    ]
    lib.quorumkit_raft_peer_plan_snapshot.argtypes = [
        _handle,
        _word,
        ctypes.POINTER(Policy),
        ctypes.c_uint8,
        ctypes.POINTER(Advice),
    ]
    lib.quorumkit_raft_capture_pool_open.argtypes = [
        ctypes.POINTER(CaptureLimits),
        ctypes.POINTER(_handle),
    ]
    lib.quorumkit_raft_capture_pool_close.argtypes = [_handle]
    lib.quorumkit_raft_capture_pool_close.restype = None
    lib.quorumkit_raft_peer_request_capture.argtypes = [
        _handle,
        _word,
        _word,
        ctypes.POINTER(CaptureInterest),
    ]
    lib.quorumkit_raft_peer_check_capture.argtypes = [
        _handle,
        _word,
        CaptureWait,
        ctypes.POINTER(CaptureInterest),
    ]
    lib.quorumkit_raft_peer_reserve_capture.argtypes = [
        _handle,
        _handle,
        _word,
        ctypes.POINTER(CaptureRequest),
        ctypes.POINTER(CaptureAdmission),
    ]
    lib.quorumkit_raft_peer_publish_capture.argtypes = [
        _handle,
        _word,
        _handle,
        SnapshotBytes,
        ctypes.POINTER(Position),
    ]
    lib.quorumkit_raft_capture_ticket_close.argtypes = [_handle]
    lib.quorumkit_raft_capture_ticket_close.restype = None
    lib.quorumkit_raft_peer_snapshot.argtypes = [_handle, _word, SnapshotBytes]
    return lib
