"""Alice updates one inspection board. How can Carol read Steve without it?"""

from quorumkit import abd

with abd.Simulation(initial="Gale", values=abd.UTF8, writer=0) as boards:
    alice, bob, carol = boards.doors

    # Without a second board, Alice can save Steve only on her own disk.
    bob.crash()
    carol.crash()

    try:
        alice.write("Steve", timeout_ms=100)
    except abd.WriteUnknownError:
        print("Alice got no receipt")

    # The lights go out at the front desk. Only the disk remembers Steve.
    alice.crash()
    alice.restart()
    bob.restart()
    print("Bob:", bob.read())

    # The front desk closes again. Carol has to ask Bob's desk for help.
    alice.crash()
    carol.restart()
    print("Carol:", carol.read())
