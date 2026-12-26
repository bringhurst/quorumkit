"""Can all three cashiers see Steve?"""

import sys
from dataclasses import dataclass

from shop_pipes import Pipes

from quorumkit import raft


@dataclass
class Sign:
    name: str = "Moon"

    def rename(self, order: raft.Entry) -> None:
        self.name = order.data.decode()


local, directory = sys.argv[1:]
sign = Sign()

with raft.Peer(
    "moon", local, directory, bootstrap=["a", "b", "c"], apply=sign.rename
) as peer:
    pipes = Pipes(peer)
    proposed = False

    while sign.name == "Moon":
        status = peer.status
        if status.leader_ready and not proposed:
            peer.propose(status.term, b"Steve")
            proposed = True

        pipes.step()

    pipes.report(local, sign.name)
