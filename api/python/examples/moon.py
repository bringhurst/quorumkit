"""The leader dies after Ada pays. Which name goes on Bo's receipt?"""

from quorumkit import raft


def rename(previous: str, name: str) -> raft.Transition[str, str]:
    return raft.Transition(state=name, result=previous)


with raft.Simulation(initial="Moon", commands=raft.UTF8, apply=rename) as shop:
    first = shop.wait_for_leader()
    ada = first.submit("Steve")
    print("Ada replaced", ada.result)

    stopped = first.crash()
    replacement = shop.wait_for_leader()
    print("After the election:", replacement.read_with_quorum())

    bo = replacement.submit("Shirley")
    print("Bo replaced", bo.result)

    cashier = stopped.restart()
    print("After replay:", cashier.read_at_least(bo.position))
