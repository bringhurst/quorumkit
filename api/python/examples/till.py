"""Ada pays $3. Will the next leader remember the sale?"""

from quorumkit import raft


def sell(total: int, price: int) -> raft.Transition[int, str]:
    return raft.Transition(state=total + price, result=f"Paid ${price}")


with raft.Simulation(initial=0, commands=raft.INT64, apply=sell) as shop:
    leader = shop.wait_for_leader()
    ada = leader.submit(3)
    print(ada.result)
    print("Total:", leader.read_with_quorum())

    stopped = leader.crash()
    replacement = shop.wait_for_leader()
    print("After the election:", replacement.read_with_quorum())

    bo = replacement.submit(2)
    cashier = stopped.restart()
    print("After replay:", cashier.read_at_least(bo.position))
