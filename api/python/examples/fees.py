"""The front desk lost power after Alice paid $3. Will it count Bob's $2?"""

from quorumkit import raft


def collect(total: int, fee: int) -> raft.Transition[int, str]:
    # Every voter runs this rule, including on replay. Print only in the caller.
    return raft.Transition(state=total + fee, result=f"Paid ${fee}")


with raft.Simulation(initial=0, commands=raft.INT64, apply=collect) as book:
    leader = book.wait_for_leader()
    alice = leader.submit(3)
    print(alice.result)
    print("Total:", leader.read_with_quorum())

    stopped = leader.crash()
    replacement = book.wait_for_leader()
    print("After the election:", replacement.read_with_quorum())

    bob = replacement.submit(2)
    desk = stopped.restart()
    print("After replay:", desk.read_at_least(bob.position))

    # Alice's position sets a minimum. It cannot rewind the fee book.
    print("With Alice's receipt:", desk.read_at_least(alice.position))
