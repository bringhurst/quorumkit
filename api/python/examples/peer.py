"""Can all three cashiers see Steve?"""

import sys
from dataclasses import dataclass
from pathlib import Path

from quorumkit import raft


@dataclass
class Sign:
    name: str = "Moon"

    def rename(self, order: raft.Entry) -> None:
        self.name = order.data.decode()


local, directory, keys, running = sys.argv[1:]
sign = Sign()

with raft.Peer(
    "moon", local, directory, bootstrap=["a", "b", "c"], apply=sign.rename
) as peer:
    peer.connect(keys, timeout_ms=500)

    proposed = False
    while sign.name == "Moon":
        status = peer.status
        if status.leader_ready and not proposed:
            peer.propose(status.term, b"Steve")
            proposed = True

        peer.step()

    print(sign.name, flush=True)
    while Path(running).exists():
        peer.step(50)
