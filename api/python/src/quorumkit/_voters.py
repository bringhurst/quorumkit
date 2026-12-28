"""Can A and B afford another outage while D joins the group?

Number each voter once across both lists. Ask the same Lean rule used
by the C API to check the remaining votes. See the Raft paper, §6.
"""

import ctypes
from collections.abc import Iterable

from quorumkit import _native


class _Configuration(ctypes.Structure):
    _fields_ = [
        ("voters", ctypes.POINTER(ctypes.c_uint64)),
        ("count", ctypes.c_size_t),
        ("old_voters", ctypes.POINTER(ctypes.c_uint64)),
        ("old_count", ctypes.c_size_t),
    ]


_can_lose = _native.library.quorumkit_raft_can_lose
_can_lose.argtypes = [
    _Configuration,
    ctypes.POINTER(ctypes.c_uint64),
    ctypes.c_size_t,
    ctypes.c_uint64,
]
_can_lose.restype = ctypes.c_bool


def encode_name(value: str) -> bytes:
    if type(value) is not str:
        raise TypeError("Use a string for a group or voter name")

    if not 1 <= len(value) <= 256 or "\0" in value:
        raise ValueError("Use 1 to 256 UTF-8 bytes without a zero byte")

    name = value.encode()
    if len(name) > 256:
        raise ValueError("Use 1 to 256 UTF-8 bytes without a zero byte")
    return name


def _number(voters: Iterable[str], ids: dict[str, int]) -> list[int]:
    if isinstance(voters, str):
        raise TypeError("Pass a collection of voter names")

    result: list[int] = []
    for voter in voters:
        if len(result) == 512:
            raise ValueError("A list can have at most 512 voters")

        encode_name(voter)
        result.append(ids.setdefault(voter, len(ids)))

    if not result or len(set(result)) != len(result):
        raise ValueError("Pass 1 to 512 distinct voters")
    return result


class Voters:
    """Try a Raft voter list without contacting a replica.

    Pass old_voters during a joint change. Each list needs 1 to 512
    distinct names of 1 to 256 UTF-8 bytes without a zero byte. A voter
    on both lists counts once on each.
    """

    def __init__(
        self, voters: Iterable[str], *, old_voters: Iterable[str] | None = None
    ) -> None:
        self._ids: dict[str, int] = {}
        new = _number(voters, self._ids)
        old = [] if old_voters is None else _number(old_voters, self._ids)

        self._configuration = _Configuration(
            (ctypes.c_uint64 * len(new))(*new),
            len(new),
            (ctypes.c_uint64 * len(old))(*old),
            len(old),
        )

    def can_lose(self, available: Iterable[str], losses: int) -> bool:
        """Will every list keep a majority after any `losses` more outages?

        Pass zero to check the voters on hand. Repeated names and outsiders
        have no effect. Assume the survivors can communicate and vote.
        False also covers failure to start the native runtime.
        """
        losses = _native.uint64(losses)
        if isinstance(available, str):
            raise TypeError("Pass a collection of voter names")

        up = set()
        for voter in available:
            if type(voter) is not str:
                raise TypeError("Use a string for a voter name")

            if voter in self._ids:
                up.add(self._ids[voter])

        peers = (ctypes.c_uint64 * len(up))(*up)
        return bool(_can_lose(self._configuration, peers, len(up), losses))
