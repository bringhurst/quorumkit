"""Ada gets Steve to C before losing power. Can Bo finish the write?"""

from quorumkit import abd


def main() -> None:
    shop = abd.Group(3, 2, 2)
    bo = abd.Request(owner=1, sequence=1)
    steve = shop.successor(writer=0, reserved=0, observed=abd.INITIAL)
    doors = {1: (abd.INITIAL, b"Moon"), 2: (steve, b"Steve")}

    reports = [abd.Report(peer, bo, tag) for peer, (tag, _) in doors.items()]
    source = shop.select(bo, reports)
    if source is None:
        return

    tag, name = doors[source]

    # B saves Bo's copy. A later order reaches B before it replies.
    stored, old = doors[1]
    if shop.should_replace(stored, tag, same_value=old == name):
        doors[1] = tag, name

    shirley = shop.successor(
        writer=0, reserved=steve.counter, observed=abd.INITIAL
    )
    doors[1] = shirley, b"Shirley"
    copies = [
        abd.Ack(peer, bo, tag, saved) for peer, (saved, _) in doors.items()
    ]
    if shop.acknowledged(bo, tag, copies):
        print(name.decode())


if __name__ == "__main__":
    main()
