"""Can A post the next inspection after the other four voters go home?"""

import sys
import time
from collections.abc import Callable
from dataclasses import replace
from pathlib import Path

from quorumkit import raft

IMAGE_SIZE = 64 * 1024 * 1024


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


def capture(
    peer: raft.Peer, edits: list[raft.Entry], term: int, *, transfer: bool
) -> None:
    peer.pace_snapshot_transfers(raft.SnapshotRate(8 << 20, 68 << 20))
    with raft.TransferPool(
        jobs=1, memory_bytes=476 << 20, packet_copies=6, turn_ms=500
    ) as packets:
        peer.share_snapshot_transfers(packets)

    # Simulate a full volume before giving the writer 128 MiB to use.
    index = 2 if transfer else 20
    request = raft.SnapshotRequest(
        policy=raft.SnapshotPolicy(max_log_entries=index),
        check=raft.SnapshotCheck.ROUTINE,
        max_state_bytes=IMAGE_SIZE,
        host_bytes=128 << 20,
        growth_bytes=8 << 20,
        block_bytes=4096,
        deadline_ms=time.monotonic_ns() // 1_000_000 + 9000,
        free_bytes=16 << 20,
        minimum=index,
    )
    with raft.SnapshotPool(
        jobs=1,
        memory_bytes=512 << 20,
        staging_bytes=68 << 20,
        reserve_bytes=16 << 20,
    ) as pool:
        with pool.reserve(peer, request) as low:
            assert low == raft.SnapshotSkipped(raft.SnapshotSkip.RESERVE)

        request = replace(request, free_bytes=128 << 20)
        with pool.reserve(peer, request) as job:
            assert isinstance(job, raft.SnapshotTicket)
            assert (
                job.index == index
                and job.trigger is raft.SnapshotAction.ENTRIES
            )
            state = b"".join(edit.data for edit in edits)
            if transfer:
                state = state.ljust(IMAGE_SIZE, b"\0")
            assert job.publish(state) == raft.LogPosition(term, index)
            del state
        with pool.reserve(peer, request) as covered:
            assert covered == raft.SnapshotSkipped(
                raft.SnapshotSkip.UNCHANGED, index
            )


def check_image(
    peer: raft.Peer, term: int, *, transfer: bool, restored: bool
) -> None:
    cut = raft.LogPosition(term, 2 if transfer else 20)
    gus = raft.LogPosition(term, 6 if transfer else 21)
    view = peer.diagnostics
    assert not view.stopped and not view.needs_drain
    assert view.image_step is raft.ImageStep.IDLE
    log = view.log
    assert log and log.snapshot == cut and log.first_index == cut.index + 1
    assert (
        log.tip and log.tip.index >= log.committed >= log.applied >= gus.index
    )
    assert view.last_restore == (cut if restored else None)
    assert view.last_update == gus

    size = 121 if transfer else 27
    plan = peer.plan_snapshot(raft.SnapshotPolicy(max_log_bytes=size))
    assert plan.action is raft.SnapshotAction.BYTES and plan.due
    assert plan.usage.latest_change == gus.index
    assert plan.usage.applied >= gus.index
    # Entries after Gus are election no-ops with a 24-byte header.
    assert plan.usage.since_snapshot == raft.LogSize(
        plan.usage.applied - cut.index,
        size + 24 * (plan.usage.applied - gus.index),
    )

    seen = peer.installations
    assert seen.reopened + seen.activated == int(restored)
    assert seen.validated == seen.published == seen.ready == seen.activated
    if seen.activated:
        assert seen.cut == cut and seen.first_index == 1
        assert seen.publication is raft.InstallPublication.PUBLISHED
        assert seen.through is raft.InstallStep.LOAD_RETURNED
        assert seen.offers == 1 + seen.covered
        assert seen.image_bytes == seen.offers * (IMAGE_SIZE + 66)

    sent = peer.snapshot_transfers
    assert not sent.saturated and not sent.outstanding
    assert sent.replies + sent.no_reply == sent.encoded
    if transfer and not restored:
        assert sent.latest == cut and sent.encoded == sent.retries + 1
        assert sent.replies and sent.peak_request_bytes == IMAGE_SIZE + 97
        assert sent.request_bytes == sent.encoded * (IMAGE_SIZE + 97)
        assert sent.retry_bytes == sent.retries * (IMAGE_SIZE + 97)
    else:
        assert not sent.encoded and sent.latest is None

    batch = peer.take_snapshot_saves()
    assert batch.dropped == 0
    if restored:
        assert not batch.records and peer.latest_snapshot_save is None
    else:
        (saved,) = batch.records
        assert peer.latest_snapshot_save == saved
        assert saved.result is raft.SaveResult.COMPLETE and saved.cut == cut
        assert saved.trigger is raft.SnapshotAction.ENTRIES
        assert saved.state_bytes == (IMAGE_SIZE if transfer else 12)
        assert saved.image_bytes == (IMAGE_SIZE + 66 if transfer else 77)


def main(
    phase: str, local: str, log: str, keys: str, running: str, *last: str
) -> None:
    edits: list[raft.Entry] = []
    leader = local == "a"
    term = None
    transfer = phase in ("transfer", "replay")
    reopen = phase in ("reopen", "snapshot", "restore", "replay")

    def prepare(image: raft.Entry) -> Callable[[], None]:
        assert not edits
        if transfer:
            assert image.position.index == 2 and len(image.data) == IMAGE_SIZE
            assert image.data.startswith(b"Steve")
            assert image.data.count(b"\0") == IMAGE_SIZE - 5
            image = raft.Entry(image.position, b"Steve")
        else:
            assert image.position.index == 20 and image.data == b"SteveShirley"
        return lambda: edits.append(image)

    with (
        raft.TransferPool(
            jobs=1, memory_bytes=476 << 20, packet_copies=6, turn_ms=500
        ) as stages,
        raft.Peer(
            "registry",
            local,
            log,
            apply=edits.append,
            prepare_restore=prepare,
            snapshot_format="padded/1" if transfer else "names/1",
            bootstrap=[local] if leader and not reopen else None,
            join_as_learner=not leader and not reopen,
        ) as peer,
    ):
        if not leader and not reopen:
            peer.share_snapshot_installs(stages)

        peer.connect(keys, timeout_ms=9000 if transfer else 500)
        if reopen:
            group, old_term, index = last[:3]
            position = raft.LogPosition(int(old_term), int(index))
            committed = raft.CommitPosition(group, position)
            while not peer.has_applied(committed):
                peer.step()

            if phase in ("restore", "replay"):
                assert peer.installations.reopened == 1
                check_image(
                    peer, position.term, transfer=transfer, restored=True
                )
            print("".join(edit.data.decode() for edit in edits), flush=True)
            if phase == "replay":
                while Path(running).exists():
                    peer.step(50)
                return
            if phase == "restore":
                return

        if leader:
            while not peer.status.leader_ready:
                peer.step()

            term = peer.status.term
            if transfer:
                peer.propose(term, b"Steve")
                assert len(edits) == 1 and edits[0].data == b"Steve"
                capture(peer, edits, term, transfer=True)
                peer.propose(term, b"Shirley")
                change(peer, term, "b", add=True)
                membership(peer, term)
                peer.propose(term, b"Gus")
            elif reopen:
                raft.Peer.retire("b", last[3], membership(peer, term))

                if phase == "snapshot":
                    capture(peer, edits, term, transfer=False)

                peer.propose(term, b"Gus")
            else:
                peer.propose(term, b"Steve")
                change(peer, term, "bcde", add=True)
                peer.propose(term, b"Shirley")

        while len(edits) < (3 if reopen or transfer else 2):
            peer.step()

        if transfer:
            assert peer.installations.reopened == 0
            check_image(peer, 2, transfer=True, restored=not leader)
        elif phase == "snapshot":
            assert term is not None
            check_image(peer, term, transfer=False, restored=False)

        if not leader and not reopen:
            peak = IMAGE_SIZE + 66 + 6 * (IMAGE_SIZE + 97) if transfer else 0
            assert stages.usage == raft.TransferUsage(
                0, 0, int(transfer), peak, 0
            )

        print("".join(edit.data.decode() for edit in edits), flush=True)
        if reopen:
            return

        # Keep serving until every voter has reported its local state.
        while Path(phase if leader and not transfer else running).exists():
            peer.step(50)

        if term is not None and not transfer:
            change(peer, term, "edcb", add=False)
            membership(peer, term)


if __name__ == "__main__":
    main(*sys.argv[1:])
