"""Can A post the next inspection after the other four voters go home?"""

import sys
from collections.abc import Callable
from pathlib import Path

from quorumkit import raft


def membership(peer: raft.Peer, term: int) -> raft.Membership:
    read = peer.read_membership(term)
    while (view := peer.check_membership(read)) is None:
        peer.step()

    assert view.stable
    print(
        view.group,
        view.term,
        view.configuration_index,
        view.applied,
        "".join(view.voters),
        flush=True,
    )
    return view


def change(peer: raft.Peer, term: int, names: str, *, add: bool) -> None:
    edit = peer.add_voter if add else peer.remove_voter
    for name in names:
        approved = membership(peer, term)
        ticket = edit(name, approved)
        while (reply := peer.check_change(ticket)) is None:
            peer.step()

        position = reply.position
        print(reply.group, position.term, position.index, flush=True)

        # A second operator approved E before D got a vote.
        if add and name == "d":
            try:
                peer.add_voter("e", approved)
            except raft.StaleMembershipError:
                print("stale abc", flush=True)
            else:
                raise AssertionError("Added E with the old voter list")


def main(
    phase: str, local: str, log: str, keys: str, running: str, *last: str
) -> None:
    edits: list[raft.Entry] = []
    leader = local == "a"
    term = None
    reopen = phase in ("reopen", "snapshot", "restore")

    def prepare(image: raft.Entry) -> Callable[[], None]:
        assert not edits and image.position.index == 20
        assert image.data == b"SteveShirley"
        return lambda: edits.append(image)

    with raft.Peer(
        "registry",
        local,
        log,
        apply=edits.append,
        prepare_restore=prepare,
        snapshot_format="names/1",
        bootstrap=[local] if leader and not reopen else None,
        join_as_learner=not leader,
    ) as peer:
        peer.connect(keys, timeout_ms=500)
        if reopen:
            group, old_term, index = last[:3]
            position = raft.LogPosition(int(old_term), int(index))
            committed = raft.CommitPosition(group, position)
            while not peer.has_applied(committed):
                peer.step()

            print("".join(edit.data.decode() for edit in edits), flush=True)
            if phase == "restore":
                return

        if leader:
            while not peer.status.leader_ready:
                peer.step()

            term = peer.status.term
            if reopen:
                raft.Peer.retire("b", last[3], membership(peer, term))

                if phase == "snapshot":
                    peer.snapshot(b"".join(edit.data for edit in edits))

                peer.propose(term, b"Gus")
            else:
                peer.propose(term, b"Steve")
                change(peer, term, "bcde", add=True)
                peer.propose(term, b"Shirley")

        while len(edits) < (3 if reopen else 2):
            peer.step()

        print("".join(edit.data.decode() for edit in edits), flush=True)
        if reopen:
            return

        # Keep serving until every voter has applied Shirley.
        while Path(phase if leader else running).exists():
            peer.step(50)

        if term is not None:
            change(peer, term, "edcb", add=False)
            membership(peer, term)


if __name__ == "__main__":
    main(*sys.argv[1:])
