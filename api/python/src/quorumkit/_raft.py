"""Which voter applied the command? Copy the command before the next call.

See quorumkit/raft/simulation.h in the same SDK as the Lean rules.
"""

import ctypes

from quorumkit._native import sibling

_lib = sibling("raft_simulation")

OK = 0
EMPTY = 1
INVALID = 2
NOT_LEADER = 3
TIMED_OUT = 4
UNKNOWN = 5
NEEDS_APPLY = 6
STOPPED = 7

Handle = ctypes.c_void_p
_word = ctypes.c_uint64


class Peer(ctypes.Structure):
    _fields_ = [("group", _word), ("id", _word), ("generation", _word)]


class Position(ctypes.Structure):
    _fields_ = [("group", _word), ("term", _word), ("index", _word)]


class Command(ctypes.Structure):
    _fields_ = [
        ("peer", Peer),
        ("position", Position),
        ("data", ctypes.POINTER(ctypes.c_uint8)),
        ("size", ctypes.c_size_t),
    ]

    def copy(self) -> bytes:
        return ctypes.string_at(self.data, self.size)

    def matches(self, peer: Peer, position: Position) -> bool:
        return bool(
            self.peer.id == peer.id
            and self.peer.generation == peer.generation
            and self.peer.group == peer.group
            and self.position.group == position.group
            and self.position.term == position.term
            and self.position.index == position.index
        )


open_group = _lib.quorumkit_raft_sim_open
open_group.argtypes = [_word, _word, ctypes.POINTER(Handle)]
open_group.restype = ctypes.c_int

close = _lib.quorumkit_raft_sim_close
close.argtypes = [Handle]
close.restype = None

next_command = _lib.quorumkit_raft_sim_next
next_command.argtypes = [Handle, ctypes.POINTER(Command)]
next_command.restype = ctypes.c_int

in_flight = _lib.quorumkit_raft_sim_in_flight
in_flight.argtypes = [Handle, ctypes.POINTER(_word)]
in_flight.restype = ctypes.c_int

wait_for_leader = _lib.quorumkit_raft_sim_wait_for_leader
wait_for_leader.argtypes = [Handle, _word, ctypes.POINTER(Peer)]
wait_for_leader.restype = ctypes.c_int

voter = _lib.quorumkit_raft_sim_voter
voter.argtypes = [Handle, _word, ctypes.POINTER(Peer)]
voter.restype = ctypes.c_int

submit = _lib.quorumkit_raft_sim_submit
submit.argtypes = [
    Handle,
    Peer,
    ctypes.c_char_p,
    ctypes.c_size_t,
    _word,
    ctypes.POINTER(Position),
]
submit.restype = ctypes.c_int

read_with_quorum = _lib.quorumkit_raft_sim_read_with_quorum
read_with_quorum.argtypes = [Handle, Peer, _word]
read_with_quorum.restype = ctypes.c_int

read_at_least = _lib.quorumkit_raft_sim_read_at_least
read_at_least.argtypes = [Handle, Peer, Position, _word]
read_at_least.restype = ctypes.c_int

crash = _lib.quorumkit_raft_sim_crash
crash.argtypes = [Handle, Peer]
crash.restype = ctypes.c_int

restart = _lib.quorumkit_raft_sim_restart
restart.argtypes = [Handle, Peer, ctypes.POINTER(Peer)]
restart.restype = ctypes.c_int
