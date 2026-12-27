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

APPLY = 0
RESTORE = 1
SEND = 2

MAX_COMMAND = 64 * 1024 * 1024
MAX_PACKET = 68 * 1024 * 1024

_word = ctypes.c_uint64
_handle = ctypes.c_void_p
_name = ctypes.c_char_p


class Ticket(ctypes.Structure):
    _fields_ = [("instance", _word), ("number", _word)]


class Position(ctypes.Structure):
    _fields_ = [("term", _word), ("index", _word)]


class Effect(ctypes.Structure):
    _fields_ = [
        ("kind", ctypes.c_int),
        ("data", Bytes),
        ("position", Position),
        ("destination", _name),
        ("ticket", Ticket),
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
            "Install the SDK with QUORUMKIT_BUILD_BRAFT_COMPAT=ON"
        ) from error

    lib.quorumkit_raft_peer_create.argtypes = [
        _name,
        _name,
        _name,
        ctypes.POINTER(_name),
        ctypes.c_size_t,
        _word,
        ctypes.POINTER(_handle),
    ]
    lib.quorumkit_raft_peer_reopen.argtypes = [
        _name,
        _name,
        _name,
        _word,
        ctypes.POINTER(_handle),
    ]
    lib.quorumkit_raft_peer_close.argtypes = [_handle]
    lib.quorumkit_raft_peer_close.restype = None

    # All other calls return a status with the default C int width.
    lib.quorumkit_raft_peer_next.argtypes = [_handle, ctypes.POINTER(Effect)]
    lib.quorumkit_raft_peer_inspect.argtypes = [_handle, ctypes.POINTER(View)]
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
    lib.quorumkit_raft_peer_receive.argtypes = [
        _handle,
        _word,
        _name,
        Bytes,
        ctypes.POINTER(Bytes),
    ]
    lib.quorumkit_raft_peer_complete.argtypes = [
        _handle,
        _word,
        _name,
        Ticket,
        Bytes,
    ]
    lib.quorumkit_raft_peer_snapshot.argtypes = [_handle, _word, Bytes]
    return lib
