"""Can Bob keep the name after the next call?

The simulator borrows the write bytes for one call. Copy a read before
using the handle again. See quorumkit/abd/simulation.h.
"""

import ctypes

from quorumkit._native import Bytes, sibling
from quorumkit.abd._rules import _Request, _Tag

OK = 0
INVALID = 1
INCOMPLETE = 2
BUSY = 5
NOT_WRITER = 6
STOPPED = 10

READ = 1
WRITTEN = 2
ALL_WRITERS = (1 << 64) - 1
MAX_VALUE = 65_536

_word = ctypes.c_uint64
_handle = ctypes.c_void_p
_lib = sibling("abd_simulation")


class Call(ctypes.Structure):
    _fields_ = [("group", _word), ("request", _Request)]


class Result(ctypes.Structure):
    _fields_ = [("kind", ctypes.c_int), ("tag", _Tag), ("value", Bytes)]


open_group = _lib.quorumkit_abd_sim_open
open_group.argtypes = [_word, _word, Bytes, _word, ctypes.POINTER(_handle)]
open_group.restype = ctypes.c_int

close = _lib.quorumkit_abd_sim_close
close.argtypes = [_handle]
close.restype = None

begin_read = _lib.quorumkit_abd_sim_begin_read
begin_read.argtypes = [_handle, _word, ctypes.POINTER(Call)]
begin_read.restype = ctypes.c_int

begin_write = _lib.quorumkit_abd_sim_begin_write
begin_write.argtypes = [_handle, _word, Bytes, ctypes.POINTER(Call)]
begin_write.restype = ctypes.c_int

wait = _lib.quorumkit_abd_sim_wait
wait.argtypes = [_handle, Call, _word, ctypes.POINTER(Result)]
wait.restype = ctypes.c_int

crash = _lib.quorumkit_abd_sim_crash
crash.argtypes = [_handle, _word]
crash.restype = ctypes.c_int

restart = _lib.quorumkit_abd_sim_restart
restart.argtypes = [_handle, _word]
restart.restype = ctypes.c_int
