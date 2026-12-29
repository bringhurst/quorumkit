"""When does each voter see the correction to Steve?"""

import sys
from dataclasses import dataclass
from pathlib import Path

from quorumkit import raft


@dataclass
class Sign:
    name: str = "Dave"

    def rename(self, entry: raft.Entry) -> None:
        self.name = entry.data.decode()


local, directory, keys, running = sys.argv[1:]
sign = Sign()

with raft.Peer(
    "registry", local, directory, bootstrap=["a", "b", "c"], apply=sign.rename
) as peer:
    peer.connect(keys, timeout_ms=500)

    proposed = False
    while sign.name == "Dave":
        # A failed start can leave this voter waiting for a majority.
        if not Path(running).exists():
            raise SystemExit("stopped before the rename")

        status = peer.status
        if status.leader_ready and not proposed:
            peer.propose(status.term, b"Steve")
            proposed = True

        peer.step()

    print(f"{local}: {sign.name}", flush=True)

    # The other offices may still need this voter to learn the commit.
    while Path(running).exists():
        peer.step(50)
