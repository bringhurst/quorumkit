"""How long can Python read a packet from C?

A rejected ACK leaves the last ping available. Copy the ping before
another event succeeds or the detector closes. See quorumkit/swim.h.
"""

import ctypes
from functools import cache

from quorumkit._native import library

MAX_PEERS = 512
MAX_HELPERS = 16
MAX_PACKET = 1143

_word = ctypes.c_uint64
_handle = ctypes.c_void_p


class Options(ctypes.Structure):
    _fields_ = [
        ("node", _word),
        ("boot", _word),
        ("wait", _word),
        ("period", _word),
        ("grace", _word),
        ("copies", _word),
        ("room", _word),
    ]


class Report(ctypes.Structure):
    _fields_ = [
        ("subject", _word),
        ("incarnation", _word),
        ("state", ctypes.c_int),
    ]


class View(ctypes.Structure):
    _fields_ = [
        ("observer", _word),
        ("report", Report),
        ("observed_at", _word),
    ]


class Packet(ctypes.Structure):
    _fields_ = [
        ("to", _word),
        ("data", ctypes.POINTER(ctypes.c_uint8)),
        ("size", ctypes.c_size_t),
    ]


class Timer(ctypes.Structure):
    _fields_ = [
        ("kind", ctypes.c_int),
        ("observer", _word),
        ("subject", _word),
        ("boot", _word),
        ("sequence", _word),
        ("incarnation", _word),
        ("due", _word),
    ]


class Result(ctypes.Structure):
    _fields_ = [
        ("outcome", ctypes.c_int),
        ("observer", _word),
        ("subject", _word),
        ("boot", _word),
        ("sequence", _word),
        ("incarnation", _word),
        ("started", _word),
        ("deadline", _word),
        ("observed_at", _word),
        ("via", _word),
    ]


class Step(ctypes.Structure):
    _fields_ = [
        ("incarnation", _word),
        ("packets", ctypes.POINTER(Packet)),
        ("packet_count", ctypes.c_size_t),
        ("timers", ctypes.POINTER(Timer)),
        ("timer_count", ctypes.c_size_t),
        ("changes", ctypes.POINTER(View)),
        ("change_count", ctypes.c_size_t),
        ("result", ctypes.POINTER(Result)),
    ]


@cache
def detector() -> ctypes.CDLL:
    # Value types also work with the default SDK. Resolve the optional
    # entry points only when the caller asks to open a detector.
    if not hasattr(library, "quorumkit_swim_open"):
        raise RuntimeError("Build with -DQUORUMKIT_BUILD_SWIM=ON")

    _step = ctypes.POINTER(Step)
    _report = ctypes.POINTER(Report)

    open_detector = library.quorumkit_swim_open
    open_detector.argtypes = [
        ctypes.POINTER(Options),
        _word,
        _report,
        ctypes.c_size_t,
        ctypes.POINTER(_handle),
        _step,
    ]
    open_detector.restype = ctypes.c_int

    probe = library.quorumkit_swim_probe
    probe.argtypes = [
        _handle,
        _word,
        _word,
        ctypes.POINTER(_word),
        ctypes.c_size_t,
        _step,
    ]
    probe.restype = ctypes.c_int

    receive = library.quorumkit_swim_receive
    receive.argtypes = [
        _handle,
        _word,
        _word,
        ctypes.POINTER(ctypes.c_uint8),
        ctypes.c_size_t,
        _step,
    ]
    receive.restype = ctypes.c_int

    timeout = library.quorumkit_swim_timeout
    timeout.argtypes = [_handle, _word, ctypes.POINTER(Timer), _step]
    timeout.restype = ctypes.c_int

    notice = library.quorumkit_swim_notice
    notice.argtypes = [_handle, _word, _report, _step]
    notice.restype = ctypes.c_int

    library.quorumkit_swim_close.argtypes = [_handle]
    library.quorumkit_swim_close.restype = ctypes.c_int
    return library


def check(status: int) -> None:
    """Only success replaces the detector and its borrowed step."""
    if status == 1:
        raise ValueError("Invalid SWIM input")
    if status == 2:
        raise OverflowError("SWIM clock or counter exhausted")
    if status != 0:
        raise RuntimeError("SWIM detector unavailable")


def close(handle: ctypes.c_void_p) -> None:
    check(library.quorumkit_swim_close(handle))
