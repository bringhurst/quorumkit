"""Alice gets Steve to C before losing power. Can Bob finish the write?"""

from quorumkit import abd


def main() -> None:
    group = abd.Group(3, 2, 2)
    bob = abd.Request(owner=1, sequence=1)
    steve = group.successor(writer=0, reserved=0, observed=abd.INITIAL)
    doors = {1: (abd.INITIAL, b"Gale"), 2: (steve, b"Steve")}

    reports = [abd.Report(peer, bob, tag) for peer, (tag, _) in doors.items()]
    source = group.select(bob, reports)
    if source is None:
        return

    tag, name = doors[source]

    # B saves Bob's copy. A later update reaches B before it replies.
    stored, old = doors[1]
    if group.should_replace(stored, tag, same_value=old == name):
        doors[1] = tag, name

    shirley = group.successor(
        writer=0, reserved=steve.counter, observed=abd.INITIAL
    )
    doors[1] = shirley, b"Shirley"
    copies = [
        abd.Ack(peer, bob, tag, saved) for peer, (saved, _) in doors.items()
    ]
    if group.acknowledged(bob, tag, copies):
        print(name.decode())


if __name__ == "__main__":
    main()
