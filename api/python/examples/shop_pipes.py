"""Wait for the next Raft timer or a message from cluster.py.

Each process opens a single voter with its own pair of pipes. The
launcher stamps the authenticated sender on every message it forwards.
"""

import os
import select
import sys
import time

from cluster import HEADER, LIMIT, PEERS

from quorumkit import raft


def _send(kind: bytes, peer: str, number: int, data: bytes) -> None:
    if len(data) > LIMIT:
        raise ValueError("Packet too large")

    header = HEADER.pack(kind, peer.encode(), number, len(data))
    sys.stdout.buffer.write(header + data)
    sys.stdout.buffer.flush()


def _read(size: int) -> bytes:
    # Read one frame at a time. Leave the next one visible to select.
    data = bytearray()
    while len(data) < size:
        chunk = os.read(sys.stdin.fileno(), size - len(data))
        if not chunk:
            raise EOFError("Launcher closed the pipe")
        data.extend(chunk)

    return bytes(data)


class Pipes:
    """Keep each outgoing request until the destination replies."""

    def __init__(self, peer: raft.Peer) -> None:
        self._peer = peer
        self._pending: dict[int, raft.Request] = {}

    def _serve(self) -> bool:
        for call in self._peer.take_requests():
            self._pending[call.number] = call
            _send(b"Q", call.destination, call.number, call.data)

        now = time.monotonic_ns() // 1_000_000
        wait = self._peer.status.deadline_ms - now
        if wait <= 0 or not select.select([sys.stdin], [], [], wait / 1000)[0]:
            self._peer.tick()
            return True

        kind, sender, number, size = HEADER.unpack(_read(HEADER.size))
        if (kind, sender, number, size) == (b"S", b"-", 0, 0):
            return False
        if sender not in PEERS or not number or size > LIMIT:
            raise ValueError("Invalid frame")

        name = sender.decode()
        packet = _read(size)
        if kind == b"Q":
            reply = self._peer.receive(name, packet)
            _send(b"R", name, number, reply)
        elif kind == b"R":
            self._peer.complete(self._pending.pop(number), name, packet)
        else:
            raise ValueError("Invalid message kind")
        return True

    def step(self) -> None:
        """Process one packet or timer while waiting for the sale."""
        if not self._serve():
            raise RuntimeError("Launcher stopped before the sale")

    def report(self, local: str, name: str) -> None:
        """Keep serving peers until all three report their local state."""
        _send(b"D", local, 0, name.encode())
        while self._serve():
            pass
