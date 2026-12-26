"""Which bytes belong to the caller?

The C register borrows inputs for one call. Copy the image before saving
it and the reply before the next event. See quorumkit/abd/register.h.
"""

import ctypes

from quorumkit._native import library
from quorumkit.abd._native import MAX_VALUE, Bytes
from quorumkit.abd._rules import _Tag

MAX_RECORD = 2 * MAX_VALUE + 2 * 255 + 256
LOST_RESERVATION = 7
BAD_IMAGE = 8
UNAVAILABLE = 9


class Options(ctypes.Structure):
    _fields_ = [
        ("name", Bytes),
        ("peer", ctypes.c_uint64),
        ("size", ctypes.c_uint64),
        ("writer", ctypes.c_uint64),
        ("initial", Bytes),
        ("encoding", Bytes),
    ]


class Image(ctypes.Structure):
    _fields_ = [("generation", ctypes.c_uint64), ("bytes", Bytes)]


class Step(ctypes.Structure):
    _fields_ = [
        ("local", _Tag),
        ("phase", ctypes.c_int),
        ("pending", ctypes.c_uint64),
        ("started", ctypes.c_uint64),
        ("result", ctypes.c_int),
        ("completed", ctypes.c_uint64),
        ("tag", _Tag),
        ("value", Bytes),
        ("destinations", ctypes.c_uint64),
        ("packet", Bytes),
    ]


Handle = ctypes.c_void_p
_save = ctypes.POINTER(Image)

create = library.quorumkit_abd_create
create.argtypes = [ctypes.POINTER(Options), ctypes.POINTER(Handle), _save]
create.restype = ctypes.c_int

reopen = library.quorumkit_abd_reopen
reopen.argtypes = [
    ctypes.POINTER(Options),
    ctypes.POINTER(Image),
    ctypes.POINTER(Handle),
    _save,
]
reopen.restype = ctypes.c_int

begin_read = library.quorumkit_abd_begin_read
begin_read.argtypes = [Handle, _save]
begin_read.restype = ctypes.c_int

begin_write = library.quorumkit_abd_begin_write
begin_write.argtypes = [Handle, Bytes, _save]
begin_write.restype = ctypes.c_int

receive = library.quorumkit_abd_receive
receive.argtypes = [Handle, ctypes.c_uint64, Bytes, _save]
receive.restype = ctypes.c_int

retry = library.quorumkit_abd_retry
retry.argtypes = [Handle, _save]
retry.restype = ctypes.c_int

release = library.quorumkit_abd_release
release.argtypes = [Handle, ctypes.POINTER(Step)]
release.restype = ctypes.c_int

close = library.quorumkit_abd_close
close.argtypes = [Handle]
close.restype = None
