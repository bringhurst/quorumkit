"""Which name goes on Alice's receipt when she corrects file 1042?"""

from quorumkit import raft


def rename(old: str, new: str) -> raft.Transition[str, str]:
    return raft.Transition(state=new, result=old)


with raft.Simulation(
    voters=1, initial="Dave", commands=raft.UTF8, apply=rename
) as registry:
    leader = registry.wait_for_leader()

    print("Before:", leader.submit("Steve").result)
    print("After:", leader.read_with_quorum())
