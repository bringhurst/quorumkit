"""Ada lost her receipt. Can Bo still read Steve?"""

from quorumkit import abd

with abd.Simulation(initial="Moon", values=abd.UTF8, writer=0) as shop:
    ada, bo, charlie = shop.doors
    bo.crash()
    charlie.crash()

    try:
        ada.write("Steve", timeout_ms=100)
    except abd.WriteUnknownError:
        print("Ada got no receipt")

    ada.crash()
    ada.restart()
    bo.restart()
    print("Bo:", bo.read())

    ada.crash()
    charlie.restart()
    print("Charlie:", charlie.read())
