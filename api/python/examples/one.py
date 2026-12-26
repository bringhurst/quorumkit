"""What was the Moon called before Steve?"""

from quorumkit import raft


def rename(old: str, new: str) -> raft.Transition[str, str]:
    return raft.Transition(state=new, result=old)


with raft.Simulation(
    voters=1, initial="Moon", commands=raft.UTF8, apply=rename
) as shop:
    leader = shop.wait_for_leader()
    print("Before:", leader.submit("Steve").result)
    print("After:", leader.read_with_quorum())
