"""Alice corrects the register and the leader fails. Which name will Bob replace?"""

from quorumkit import raft


def rename(previous: str, name: str) -> raft.Transition[str, str]:
    return raft.Transition(state=name, result=previous)


with raft.Simulation(
    initial="Dave", commands=raft.UTF8, apply=rename
) as registry:
    first = registry.wait_for_leader()
    alice = first.submit("Steve")
    print("Alice replaced", alice.result)

    stopped = first.crash()
    replacement = registry.wait_for_leader()
    print("After the election:", replacement.read_with_quorum())

    bob = replacement.submit("Shirley")
    print("Bob replaced", bob.result)

    voter = stopped.restart()
    print("After replay:", voter.read_at_least(bob.position))
