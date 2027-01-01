"""A and B elect A with C unplugged. Which replies can A count?"""

import copy
import dataclasses
import os
import sys
from collections.abc import Callable, Sequence
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
from typing import TypeVar

import pytest
from invalid import rejects

from quorumkit import raft
from quorumkit._native import path

SUFFIX = "dylib" if sys.platform == "darwin" else "so"
LIVE = path.with_name(f"libquorumkit_raft_peer.{SUFFIX}").is_file()
Result = TypeVar("Result")
Ticket = TypeVar("Ticket")


@pytest.mark.skipif(not LIVE, reason="SDK has no live voter")
class TestPeer:
    @pytest.fixture(autouse=True)
    def cluster(self, tmp_path: Path) -> None:
        self.root = tmp_path
        self.now = 10
        self.entries: dict[str, list[raft.Entry]] = {
            peer: [] for peer in "abcd"
        }

    def peer(
        self,
        local: str = "a",
        bootstrap: Sequence[str] | None = None,
        *,
        apply: Callable[[raft.Entry], None] | None = None,
        restore: Callable[[raft.Entry], None] | None = None,
        join_as_learner: bool = False,
    ) -> raft.Peer:
        def prepare(image: raft.Entry) -> Callable[[], None]:
            assert restore is not None
            return lambda: restore(image)

        return raft.Peer(
            "registry",
            local,
            self.root / local,
            bootstrap=bootstrap,
            clock_ms=lambda: self.now,
            apply=apply if apply is not None else self.entries[local].append,
            prepare_restore=prepare if restore is not None else None,
            snapshot_format="sign/1" if restore is not None else None,
            join_as_learner=join_as_learner,
        )

    def advance(self, peer: raft.Peer) -> None:
        self.now = peer.status.deadline_ms
        peer.tick()

    def test_snapshot_state_sizes(self) -> None:
        limit = 64 * 1024 * 1024
        total = 0

        def charge(entry: raft.Entry) -> None:
            nonlocal total
            assert entry.data == b"1"
            total += 1

        def restore(entry: raft.Entry) -> None:
            nonlocal total
            assert entry.position.index == 4 and len(entry.data) == limit
            assert entry.data.count(b"\x03") == limit
            total = 3

        with self.peer(bootstrap=["a"], apply=charge, restore=restore) as a:
            self.advance(a)
            term = a.status.term
            assert a.latest_snapshot_save is None
            for size in (0, 1, limit - 1, limit):
                a.snapshot(bytes([total]) * size)
                a.propose(term, b"1")

            for size in (limit + 1, 68 * 1024 * 1024):
                message = f"Snapshot state: {size} bytes, limit {limit}"
                with pytest.raises(ValueError, match=message):
                    a.snapshot(bytes([total]) * size)
                assert total == 4 and a.status.applied == 5
            last = a.propose(term, b"1")
            assert total == 5 and last.index == 6
            batch = a.take_snapshot_saves()
            assert len(batch.records) == 6 and batch.dropped == 0
            saved = batch.records[3]
            assert saved.result is raft.SaveResult.COMPLETE
            assert saved.cut == raft.LogPosition(term, 4)
            assert saved.owner_ms == self.now
            assert saved.image_bytes > saved.state_bytes == limit
            assert saved.elapsed_ns >= saved.encode_ns + saved.publish_ns
            assert a.take_snapshot_saves() == raft.SnapshotSaves((), 0)

        assert a.latest_snapshot_save == batch.records[-1]
        assert batch.records[-1].result is raft.SaveResult.TOO_LARGE
        assert batch.records[-1].cut is None
        total = 0
        with self.peer(apply=charge, restore=restore) as reopened:
            assert total == 3 and reopened.latest_snapshot_save is None
            self.advance(reopened)
            assert total == 5 and reopened.progress.last_update == last

    def test_plan_above_the_snapshot(self) -> None:
        images: list[raft.Entry] = []
        policy = raft.SnapshotPolicy(max_log_bytes=28, max_age_ms=10, min_gap=2)
        with self.peer(bootstrap=["a"], restore=images.append) as a:
            self.advance(a)
            term = a.status.term
            cut = a.propose(term, b"41:7")
            a.snapshot(b"7")
            assert (
                a.plan_snapshot(policy).action is raft.SnapshotAction.UNCHANGED
            )
            first = a.propose(term, b"42:2")
            start = self.now
            self.now += 9
            early = a.plan_snapshot(policy)
            assert early.usage.snapshot == cut and early.usage.tip == first
            assert early.usage.oldest_ms == start
            assert early.usage.since_snapshot == raft.LogSize(1, 28)
            assert early.usage.waiting == raft.LogSize(0, 0)
            assert not early.due and early.deadline_ms == start + 10
            assert a.plan_snapshot(policy, raft.SnapshotCheck.PRESSURE).due

            self.now += 1
            due = a.plan_snapshot(policy)
            assert due.due and due.action is raft.SnapshotAction.AGE
            assert due.usage == early.usage and due.deadline_ms is None
            current = a.diagnostics.log
            assert current and current.snapshot == cut
            for value in (0, -1, 1 << 64):
                with pytest.raises((ValueError, OverflowError)):
                    a.plan_snapshot(raft.SnapshotPolicy(max_age_ms=value))
            assert a.plan_snapshot(policy) == due

        with self.peer(restore=images.append) as back:
            waiting = back.plan_snapshot(policy)
            assert waiting.usage.waiting == raft.LogSize(1, 28)
            assert waiting.usage.latest_change is None
            self.advance(back)
            recovered = back.plan_snapshot(policy)
            assert recovered.action is raft.SnapshotAction.RECOVERED
            assert recovered.usage.oldest_ms is None
            assert recovered.usage.latest_change == first.index
            assert recovered.usage.since_snapshot == raft.LogSize(2, 52)
            assert back.latest_snapshot_save is None
            assert images == [raft.Entry(cut, b"7")]

    def test_stalled_snapshot_reader(self) -> None:
        with self.peer(bootstrap=["a"], restore=lambda _: None) as a:
            for _ in range(19):
                with pytest.raises(ValueError):
                    a.snapshot(b"")
            self.advance(a)
            a.snapshot(b"\x00\xff")

        batch = a.take_snapshot_saves()
        assert len(batch.records) == 16 and batch.dropped == 4
        assert all(x.result is raft.SaveResult.REFUSED for x in batch.records)
        assert a.take_snapshot_saves() == raft.SnapshotSaves((), 0)
        last = a.latest_snapshot_save
        assert last and last.result is raft.SaveResult.COMPLETE
        assert last.cut and last.cut.index == 1 and last.state_bytes == 2

    def test_directory_owner_and_snapshot(self) -> None:
        images: list[raft.Entry] = []
        with self.peer(bootstrap=["a"], restore=images.append) as a:
            with pytest.raises(OSError):
                self.peer().__enter__()
            with pytest.raises(RuntimeError):
                a.__enter__()
            with pytest.raises(TypeError):
                copy.copy(a)
            with ThreadPoolExecutor(1) as other:
                for call in (
                    a.close,
                    a.tick,
                    a.take_requests,
                    lambda: a.progress,
                    lambda: a.diagnostics,
                    lambda: a.installations,
                    lambda: a.plan_snapshot(raft.SnapshotPolicy()),
                    lambda: a.latest_snapshot_save,
                    a.take_snapshot_saves,
                ):
                    with pytest.raises(RuntimeError):
                        other.submit(call).result()

            with pytest.raises(raft.NotLeaderError):
                a.propose(1, b"Steve")
            self.advance(a)
            term = a.status.term
            assert a.status.leader_ready
            with pytest.raises(raft.NotLeaderError):
                a.propose(term - 1, b"")

            first = a.propose(term, b"")
            edit = a.propose(term, b"S\0\xff")
            assert self.entries["a"] == [
                raft.Entry(first, b""),
                raft.Entry(edit, b"S\x00\xff"),
            ]
            a.snapshot(b"\0image")

        with pytest.raises(RuntimeError):
            a.tick()
        with pytest.raises(OSError):
            self.peer(bootstrap=["a"]).__enter__()
        with pytest.raises(OSError, match="Cannot open"):
            self.peer().__enter__()

        def broken(image: raft.Entry) -> None:
            assert image.position == edit
            raise ValueError("Invalid application image")

        with pytest.raises(raft.ApplicationError) as failure:
            self.peer(restore=broken).__enter__()
        assert isinstance(failure.value.__cause__, ValueError)
        with self.peer(restore=images.append) as reopened:
            assert images == [raft.Entry(edit, b"\x00image")]
            assert reopened.status.applied == edit.index
            assert reopened.progress == raft.ApplicationProgress(
                "registry", edit
            )

            # The snapshot covers the first correction as well as the
            # last one. Only the last entry's term survives on disk.
            assert reopened.has_applied(raft.CommitPosition("registry", first))
            assert reopened.has_applied(raft.CommitPosition("registry", edit))
            rejects("Pass a CommitPosition", reopened.has_applied, edit)
            with pytest.raises(ValueError, match="this group"):
                reopened.has_applied(raft.CommitPosition("fees", edit))
            with pytest.raises(OverflowError):
                bad = raft.LogPosition(term, 1 << 64)
                reopened.has_applied(raft.CommitPosition("registry", bad))

        (self.root / "a/quorumkit/identity.v1").write_bytes(b"bad")
        with pytest.raises(OSError):
            self.peer().__enter__()
        with pytest.raises(OSError):
            self.peer(bootstrap=["a"]).__enter__()

    def test_reject_damage_before_log_repair(self) -> None:
        images: list[raft.Entry] = []
        with self.peer(bootstrap=["a"], restore=images.append) as a:
            self.advance(a)
            cut = a.propose(a.status.term, b"7")
            a.snapshot(b"7")
            fee = a.propose(a.status.term, b"2")

        root = self.root / "a/quorumkit"
        image = root / "image"
        original = image.read_bytes()
        (tail,) = (root / "log").glob("log_inprogress_*")
        saved = tail.read_bytes()
        tail.write_bytes(saved + b"x")

        # A failed open must leave even a torn suffix alone. The valid
        # image lets ordinary recovery trim the suffix on the next open.
        for damaged in (original[:-1], original[:-5] + b"6" + original[-4:]):
            image.write_bytes(damaged)
            with pytest.raises(OSError, match="Cannot open"):
                self.peer(restore=images.append).__enter__()
            assert not images
            assert image.read_bytes() == damaged
            assert tail.read_bytes() == saved + b"x"

        # A missing image leaves a gap below the log's first entry.
        # No amount of tail repair could recover the earlier fee.
        image.unlink()
        with pytest.raises(OSError, match="Cannot open"):
            self.peer(restore=images.append).__enter__()
        assert not images and not image.exists()
        assert tail.read_bytes() == saved + b"x"

        image.write_bytes(original)

        # The checksum is valid. A decoder can still reject the state.
        # Keep the torn suffix until a working reader accepts the image.
        def reject(candidate: raft.Entry) -> Callable[[], None]:
            assert candidate == raft.Entry(cut, b"7")
            raise ValueError("Cannot decode this book")

        failed = raft.Peer(
            "registry",
            "a",
            self.root / "a",
            apply=images.append,
            prepare_restore=reject,
            snapshot_format="sign/1",
        )
        with pytest.raises(raft.ApplicationError) as failure, failed:
            pytest.fail("Opened an unreadable book")
        assert isinstance(failure.value.__cause__, ValueError)
        assert failed.progress.last_update is None
        view = failed.diagnostics
        assert view.stopped and view.needs_drain and view.log is None
        assert view.image_step is raft.ImageStep.CHECK_REOPEN
        assert view.last_restore is None and view.last_update is None
        assert not images
        assert tail.read_bytes() == saved + b"x"
        assert image.read_bytes() == original

        with self.peer(restore=images.append) as recovered:
            assert images == [raft.Entry(cut, b"7")]
            assert tail.read_bytes() == saved
            self.advance(recovered)
            assert recovered.progress.last_update == fee
            assert self.entries["a"][-1] == raft.Entry(fee, b"2")

    def test_finish_matching_snapshot_cut(self) -> None:
        root = self.root / "a/quorumkit"
        marker = root / "log/log_meta"
        images: list[raft.Entry] = []
        with self.peer(bootstrap=["a"], restore=images.append) as a:
            self.advance(a)
            term = a.status.term
            for _ in range(5):
                a.propose(term, b"0")
            cut = a.propose(term, b"7")
            assert cut.index == 7
            initial = marker.read_bytes()
            (old,) = marker.parent.glob("log_inprogress_*")
            prefix = old.read_bytes()
            a.snapshot(b"7")
            compacted = marker.read_bytes()
            fee = a.propose(term, b"2")
            assert fee.index == 8

        # Recreate a crash after publishing the image and before advancing
        # log_meta. One file spans the cut and includes the next fee.
        (new,) = marker.parent.glob("log_inprogress_*")
        suffix = new.read_bytes()
        new.unlink()
        old.write_bytes(prefix + suffix)
        marker.write_bytes(initial)
        self.entries["a"].clear()

        # A failed decoder must leave the entire overlap for the next owner.
        def refuse(_: raft.Entry) -> Callable[[], None]:
            raise ValueError("Unknown book")

        with (
            pytest.raises(raft.ApplicationError),
            raft.Peer(
                "registry",
                "a",
                self.root / "a",
                apply=images.append,
                prepare_restore=refuse,
                snapshot_format="sign/1",
            ),
        ):
            pytest.fail("Opened the wrong book")
        assert marker.read_bytes() == initial and not images
        assert old.read_bytes() == prefix + suffix

        with self.peer(restore=images.append) as back:
            assert back.progress.last_update == cut
            assert marker.read_bytes() == compacted
            assert old.read_bytes() == prefix + suffix
            assert not self.entries["a"]

        # An already completed cut needs no second marker replacement.
        with (
            marker.open("rb") as first,
            self.peer(restore=images.append) as back,
        ):
            assert os.path.samestat(marker.stat(), os.fstat(first.fileno()))
            assert images == [raft.Entry(cut, b"7")] * 2
            assert not back.has_applied(raft.CommitPosition("registry", fee))
            self.advance(back)
            assert self.entries["a"] == [raft.Entry(fee, b"2")]
            assert back.progress.last_update == fee

    def test_invalid_arguments(self) -> None:
        for names in ([], "a", ["a", "a"], ["b"], ["a", "a\0b"], ["a"] * 513):
            with pytest.raises(ValueError), self.peer(bootstrap=names):
                pytest.fail("Opened a bad roster")

        for name in ("", "a\0", "é" * 129):
            with pytest.raises(ValueError):
                raft.Peer(name, "a", self.root, apply=print)
        with pytest.raises(ValueError):
            raft.Peer("registry", "a", "bad\0path", apply=print)
        assert not (self.root / "a").exists()

        with self.peer(bootstrap=["a"]) as a:
            self.now -= 1
            with pytest.raises(ValueError):
                a.tick()
            self.advance(a)
            with pytest.raises(ValueError):
                a.snapshot(b"image")
            with pytest.raises(TypeError):
                a.propose(True, b"")
            rejects(
                "Encode the value as bytes", a.propose, a.status.term, "Steve"
            )
            for term in (-1, 1 << 64):
                with pytest.raises(OverflowError):
                    a.propose(term, b"")

            self.now = 1 << 64
            with pytest.raises(OverflowError):
                a.tick()
            assert a.status.applied == 1

    def test_cancel_while_applying_and_recover_the_result(self) -> None:
        saved: dict[bytes, int] = {}
        replies: dict[raft.LogPosition, int] = {}

        def apply(entry: raft.Entry) -> None:
            # One $3 appointment for each request ID. A repeated ID gets
            # the first total even after a second charge and a restart.
            if entry.data not in saved:
                saved[entry.data] = 3 * (len(saved) + 1)
            replies[entry.position] = saved[entry.data]

        def hang_up(entry: raft.Entry) -> None:
            if entry.data == b"41":
                with pytest.raises(RuntimeError, match="in progress"):
                    lost.close()
                answer = caller.submit(lost.cancel).result(timeout=5)
                assert answer is raft.WriteOutcome.UNKNOWN
            apply(entry)

        with (
            ThreadPoolExecutor(1) as caller,
            self.peer(bootstrap=["a"], apply=hang_up) as a,
        ):
            self.advance(a)
            term = a.status.term
            deadline = self.now + 10

            with a.queue_write(term, b"41", deadline_ms=deadline) as early:
                with pytest.raises(TypeError):
                    copy.copy(early)
                answer = caller.submit(early.cancel).result(timeout=5)
                assert answer is raft.WriteOutcome.CANCELLED
                with pytest.raises(raft.WriteCancelledError):
                    a.start_write(early)
            with pytest.raises(RuntimeError, match="open write"):
                early.cancel()
            with pytest.raises(RuntimeError, match="stopped"):
                a.start_write(early)

            with a.queue_write(term, b"41", deadline_ms=deadline) as lost:
                assert a.check_write(lost, replies.__getitem__) is None
                assert a.start_write(lost).index == 2
                with pytest.raises(raft.OutcomeUnknownError):
                    a.check_write(lost, replies.__getitem__)

            with a.queue_write(term, b"42", deadline_ms=deadline) as late:
                assert a.start_write(late).index == 3
                self.now = deadline
                with pytest.raises(raft.OutcomeUnknownError):
                    a.check_write(late, replies.__getitem__)
            assert saved == {b"41": 3, b"42": 6}

        saved.clear()
        replies.clear()
        with self.peer(apply=apply) as recovered:
            self.advance(recovered)
            term = recovered.status.term
            with recovered.queue_write(
                term, b"41", deadline_ms=self.now + 10
            ) as retry:
                position = recovered.start_write(retry)
                assert position == raft.LogPosition(term, 5)
                reply = recovered.check_write(retry, replies.__getitem__)
                assert reply == raft.Applied(
                    raft.CommitPosition("registry", position), 3
                )
                assert retry.cancel() is raft.WriteOutcome.APPLIED
                assert saved == {b"41": 3, b"42": 6}

    def test_write_deadline_and_owner(self) -> None:
        with self.peer(bootstrap=["a"]) as a, self.peer("b", ["b"]) as b:
            self.advance(a)
            term = a.status.term
            end = self.now + 1
            rejects("Pass a queued write", a.start_write, a)
            rejects("Pass a queued write", a.check_write, a, print)
            with pytest.raises(OverflowError):
                a.queue_write(term, b"", deadline_ms=1 << 64)
            with (
                pytest.raises(raft.NotLeaderError),
                a.queue_write(term - 1, b"", deadline_ms=end),
            ):
                pytest.fail("Queued a write for an earlier term")

            with a.queue_write(term, b"Steve", deadline_ms=end) as write:
                with pytest.raises(ValueError):
                    b.start_write(write)
                with pytest.raises(ValueError):
                    b.check_write(write, print)

                self.now = end
                with pytest.raises(raft.WriteCancelledError):
                    a.start_write(write)
                with pytest.raises(raft.WriteCancelledError):
                    a.check_write(write, print)
            assert a.status.applied == 1
            assert not self.entries["a"]

    def test_connect_before_the_first_event(self) -> None:
        with self.peer(bootstrap=["a"]) as a:
            with pytest.raises(ValueError):
                a.step(0)
            for wait in (-1, 1 << 32):
                with pytest.raises(OverflowError):
                    a.step(wait)
            with pytest.raises(TypeError):
                a.step(False)

            for timeout in (0, 60001, 1 << 32):
                with pytest.raises(ValueError):
                    a.connect(self.root, timeout_ms=timeout)
            for directory in ("", "a\0b"):
                with pytest.raises(ValueError):
                    a.connect(directory, timeout_ms=500)

            tls = path.with_name(f"libquorumkit_transport.{SUFFIX}").is_file()
            with pytest.raises(OSError if tls else ImportError):
                a.connect(self.root / "missing", timeout_ms=500)

            self.advance(a)
            with pytest.raises(RuntimeError, match="before the first"):
                a.connect(self.root, timeout_ms=500)
            assert a.status.leader_ready

        with pytest.raises(RuntimeError):
            a.step()

    def test_stop_on_failed_application(self) -> None:
        def failed(entry: raft.Entry) -> None:
            with pytest.raises(RuntimeError):
                a.close()
            with pytest.raises(RuntimeError):
                a.tick()
            with pytest.raises(RuntimeError):
                a.read_membership(1)
            raise ValueError("bad fee")

        with self.peer(bootstrap=["a"], apply=failed) as a:
            self.advance(a)
            with pytest.raises(
                raft.ApplicationError, match="registry"
            ) as failure:
                a.propose(a.status.term, b"3")
            assert a.progress == raft.ApplicationProgress("registry", None)
            assert isinstance(failure.value.__cause__, ValueError)
            with pytest.raises(RuntimeError):
                a.take_requests()

        with self.peer() as a:
            self.advance(a)
            assert [edit.data for edit in self.entries["a"]] == [b"3"]

    def test_replay_stops_at_second_callback(self) -> None:
        with self.peer(bootstrap=["a"]) as a:
            self.advance(a)
            first = a.propose(a.status.term, b"Steve")
            a.propose(a.status.term, b"Shirley")

        def apply(entry: raft.Entry) -> None:
            if entry.data == b"Shirley":
                raise ValueError("bad name")
            assert entry.position == first

        # Reopening starts a new application. Both entries come back in
        # one event. Only the first update succeeds before shutdown.
        with self.peer(apply=apply) as recovered:
            assert recovered.progress.last_update is None
            with pytest.raises(raft.ApplicationError):
                self.advance(recovered)

        assert recovered.progress == raft.ApplicationProgress("registry", first)

    def test_stop_above_snapshot(self) -> None:
        total = 0
        refuse = 0

        def charge(entry: raft.Entry) -> None:
            nonlocal total
            fee = int.from_bytes(entry.data, "big")
            if fee == refuse:
                raise ValueError("Cannot load the fee")
            total += fee

        with self.peer(bootstrap=["a"], apply=charge, restore=charge) as a:
            self.advance(a)
            cut = a.propose(a.status.term, b"\x07")
            a.snapshot(b"\x07")
            first = a.propose(a.status.term, b"\x02")
            second = a.propose(a.status.term, b"\x01")
            assert total == 10

        total = 0
        refuse = 7
        broken = self.peer(apply=charge, restore=charge)
        with pytest.raises(raft.ApplicationError), broken:
            pytest.fail("The snapshot activation failed")
        assert broken.diagnostics.image_step is raft.ImageStep.ACTIVATE_REOPEN
        assert broken.diagnostics.last_update is None and total == 0

        # Both commands arrive during the new leader's opening event.
        for fee, expected, amount in [(2, cut, 7), (1, first, 9)]:
            refuse = fee
            total = 0
            with self.peer(apply=charge, restore=charge) as back:
                assert total == 7
                with pytest.raises(raft.ApplicationError) as failure:
                    self.advance(back)
            assert isinstance(failure.value.__cause__, ValueError)
            view = back.diagnostics
            assert view.stopped and view.needs_drain
            assert view.log and view.log.applied >= second.index
            assert view.last_restore == cut and view.last_update == expected
            assert back.progress.last_update == expected and total == amount

        total = 0
        refuse = 0
        with self.peer(apply=charge, restore=charge) as recovered:
            self.advance(recovered)
            assert total == 10 and recovered.diagnostics.last_update == second

    def test_interrupt_closes_only_one_voter(self) -> None:
        def interrupted(entry: raft.Entry) -> None:
            raise KeyboardInterrupt

        with (
            self.peer(bootstrap=["a"], apply=interrupted) as a,
            self.peer("b", ["b"]) as b,
        ):
            self.advance(a)
            with pytest.raises(KeyboardInterrupt):
                a.propose(a.status.term, b"3")
            with pytest.raises(RuntimeError):
                a.tick()

            self.now = max(self.now, b.status.deadline_ms)
            b.tick()
            b.propose(b.status.term, b"5")
            assert self.entries["b"][0].data == b"5"

    def test_failed_snapshot_stops_the_voter(self) -> None:
        with self.peer(
            bootstrap=["a"], restore=lambda _: pytest.fail("Unexpected restore")
        ) as a:
            self.advance(a)
            edit = a.propose(a.status.term, b"Steve")
            (self.root / "a/quorumkit/image").mkdir()

            with pytest.raises(RuntimeError):
                a.snapshot(b"Steve")
            assert a.progress == raft.ApplicationProgress("registry", edit)
            stopped = a.diagnostics
            assert stopped.stopped and stopped.last_update == edit
            assert stopped.log is not None and stopped.log.snapshot is None
            assert stopped.log.tip == edit and stopped.log.first_index == 1
            failed = a.latest_snapshot_save
            assert failed and failed.result is raft.SaveResult.UNCHANGED
            assert failed.cut == edit
            assert a.take_snapshot_saves() == raft.SnapshotSaves((failed,), 0)
            assert a.take_snapshot_saves() == raft.SnapshotSaves((), 0)
            with pytest.raises(RuntimeError):
                a.tick()

    def deliver(self, a: raft.Peer, followers: dict[str, raft.Peer]) -> None:
        for call in a.take_requests():
            peer = followers.get(call.destination)
            reply = b"" if peer is None else peer.receive("a", call.data)
            a.complete(call, call.destination, reply)

        self.now += 100
        a.tick()

    def finish(
        self,
        a: raft.Peer,
        followers: dict[str, raft.Peer],
        check: Callable[[Ticket], Result | None],
        ticket: Ticket,
    ) -> Result:
        for _ in range(20):
            result = check(ticket)
            if result is not None:
                return result
            self.deliver(a, followers)

        pytest.fail(f"No answer for {ticket}")

    @pytest.mark.parametrize("failure", ["prepare", "activate"])
    def test_stop_while_installing_a_snapshot(self, failure: str) -> None:
        image = self.root / "b/quorumkit/image"
        events: list[str] = []
        recovered: list[raft.Entry] = []

        def prepare(candidate: raft.Entry) -> Callable[[], None]:
            events.append("prepare")
            assert candidate.data == b"7" and not image.exists()
            if failure == "prepare":
                raise ValueError("Cannot decode the book")

            def activate() -> None:
                assert image.is_file()
                events.append("activate")
                raise ValueError("Cannot install the book")

            return activate

        with self.peer(bootstrap=["a"], restore=recovered.append) as a:
            self.advance(a)
            term = a.status.term
            cut = a.propose(term, b"7")
            a.snapshot(b"7")
            fee = a.propose(term, b"2")
            current = a.check_membership(a.read_membership(term))
            assert current is not None
            change = a.add_voter("b", current)

            with raft.Peer(
                "registry",
                "b",
                self.root / "b",
                apply=self.entries["b"].append,
                prepare_restore=prepare,
                snapshot_format="sign/1",
                join_as_learner=True,
                clock_ms=lambda: self.now,
            ) as b:
                # B lacks the previous entry. A now offers its snapshot.
                self.deliver(a, {"b": b})
                (offer,) = a.take_requests()
                sent = a.snapshot_transfers
                assert (
                    sent.latest == cut and sent.encoded == sent.outstanding == 1
                )
                assert (
                    sent.request_bytes
                    == sent.peak_request_bytes
                    == len(offer.data)
                )
                assert (
                    sent.replies
                    == sent.no_reply
                    == sent.paced
                    == sent.retries
                    == 0
                )
                assert not sent.saturated and a.snapshot_transfers == sent

                # A has a second fee to save. Leave the suffix available
                # while B still needs to install the earlier image.
                request = raft.SnapshotRequest(
                    policy=raft.SnapshotPolicy(max_log_entries=1),
                    check=raft.SnapshotCheck.ROUTINE,
                    max_state_bytes=8,
                    host_bytes=256,
                    growth_bytes=4096,
                    block_bytes=4096,
                    deadline_ms=self.now + 100,
                    free_bytes=1 << 20,
                    grace=raft.SnapshotGrace(50, 4096),
                )
                with (
                    raft.SnapshotPool(
                        jobs=1,
                        memory_bytes=1 << 20,
                        staging_bytes=1 << 20,
                        reserve_bytes=4096,
                    ) as pool,
                    pool.reserve(a, request) as job,
                ):
                    assert job == raft.SnapshotSkipped(
                        raft.SnapshotSkip.REPLAY, retry_ms=self.now + 50
                    )

                with pytest.raises(raft.ApplicationError) as error:
                    b.receive("a", offer.data)
                assert isinstance(error.value.__cause__, ValueError)
                assert b.progress.last_update is None and not self.entries["b"]

            failed = b.diagnostics
            assert failed.stopped and failed.needs_drain and failed.image == cut
            assert failed.last_restore is None and failed.last_update is None
            assert failed.log is not None
            seen = b.installations
            assert seen.latest == cut and seen.offers == 1
            assert seen.image_bytes == 65
            assert seen.activated == seen.reopened == 0
            if failure == "prepare":
                assert seen.outcome is raft.OfferOutcome.CHECKING
                assert seen.cut is None and seen.first_index is None
                assert seen.validated == seen.published == seen.ready == 0
                assert failed.image_step is raft.ImageStep.CHECK_INSTALL
                assert failed.log.snapshot is None
            else:
                assert failed.image_step is raft.ImageStep.ACTIVATE_INSTALL
                assert failed.log.snapshot == cut
                assert seen.outcome is raft.OfferOutcome.READY
                assert seen.validated == seen.published == seen.ready == 1
                assert seen.publication is raft.InstallPublication.PUBLISHED
                assert seen.suffix is raft.SuffixDecision.DISCARD
                assert seen.through is raft.InstallStep.LOAD_RETURNED
                assert seen.cut == cut and seen.first_index == 1

            assert events == (
                ["prepare"] if failure == "prepare" else ["prepare", "activate"]
            )
            assert image.exists() == (failure == "activate")
            assert a.check_change(change) is None
            a.complete(offer, "b", b"")

            # A working reader either restores the publication or receives
            # it on the retry. The same new application sees one cut.
            with self.peer("b", restore=recovered.append) as back:
                added = self.finish(a, {"b": back}, a.check_change, change)
                assert added.position.index == 5
                assert recovered == [raft.Entry(cut, b"7")]
                assert self.entries["b"] == [raft.Entry(fee, b"2")]
                assert back.progress.last_update == fee
                active = back.diagnostics
                assert not active.stopped and not active.needs_drain
                assert active.image_step is raft.ImageStep.IDLE
                assert active.last_restore == cut and active.last_update == fee
                assert active.log is not None and active.log.snapshot == cut
                assert active.log.first_index == cut.index + 1
                # A failed activation left the durable cut for reopen.
                # A failed decode requires a successful install on retry.
                loaded = back.installations
                assert loaded.reopened == int(failure == "activate")
                assert loaded.activated == int(failure == "prepare")
            assert b.installations == seen and back.installations == loaded
            assert back.diagnostics.stopped and not active.stopped
            assert b.diagnostics == failed
            retry = a.snapshot_transfers
            assert retry.encoded == 2 and retry.retries == 1
            assert retry.retry_bytes == sent.request_bytes
            assert (
                retry.replies == retry.no_reply == 1 and not retry.outstanding
            )
        assert a.snapshot_transfers == retry and sent.outstanding == 1

    def test_grow_to_four_and_shrink_to_one(self) -> None:
        with (
            self.peer(bootstrap=["a"]) as a,
            self.peer("b", join_as_learner=True) as b,
            self.peer("c", join_as_learner=True) as c,
            self.peer("d", join_as_learner=True) as d,
        ):
            followers = {"b": b, "c": c, "d": d}
            self.advance(a)
            term = a.status.term

            def read() -> raft.Membership:
                return self.finish(
                    a, followers, a.check_membership, a.read_membership(term)
                )

            first = current = read()
            assert first == raft.Membership(
                "registry", term, 1, 0, ("a",), (), None
            )
            for name in "bcd":
                add = a.add_voter(name, current)
                added = self.finish(a, followers, a.check_change, add)
                before, current = current, read()
                assert current.voters == (*before.voters, name)
                assert current.stable
                assert current.old_voters == ()
                assert current.target is None
                assert added.group == "registry"
                assert added.position == raft.LogPosition(
                    term, before.applied + 2
                )
                assert current.configuration_index == added.position.index
                assert a.has_applied(added)
                assert followers[name].has_applied(added)

            # Shrinking to three still needs a majority of four
            # for the joint entry (Raft §6).
            remove = a.remove_voter("d", current)
            for _ in range(4):
                self.deliver(a, {"b": b})
                assert a.check_change(remove) is None
                assert a.status.applied == current.applied

            del followers["d"]
            removed = self.finish(a, followers, a.check_change, remove)
            assert removed.position.index == current.applied + 2
            current = read()
            assert current.voters == ("a", "b", "c")

            # A and B can now commit an edit without C or D.
            edit = a.propose(term, b"Steve")
            for _ in range(4):
                self.deliver(a, {"b": b})
            assert self.entries["a"] == [raft.Entry(edit, b"Steve")]
            assert self.entries["c"] == []

            for name in "cb":
                change = a.remove_voter(name, current)
                removed = self.finish(a, followers, a.check_change, change)
                current = read()
                assert name not in current.voters
                assert removed.position.index == current.configuration_index

            assert first.voters == current.voters
            with pytest.raises(raft.StaleMembershipError):
                a.add_voter("b", first)
            last = a.propose(term, b"Shirley")
            assert self.entries["a"][-1].position == last

            # The leader has removed D. Its live process still owns the disk.
            disk = self.root / "d"
            with pytest.raises(OSError, match="Cannot retire"):
                raft.Peer.retire("d", disk, current)

        with pytest.raises(raft.StaleMembershipError):
            raft.Peer.retire("d", disk, first)
        with pytest.raises(raft.StaleMembershipError):
            raft.Peer.retire("a", self.root / "a", current)
        with pytest.raises(ValueError, match="Invalid voter directory"):
            raft.Peer.retire("d", f"{disk}\0", current)
        rejects("approved membership", raft.Peer.retire, "d", disk, removed)

        raft.Peer.retire("d", disk, current)
        raft.Peer.retire("d", disk, current)
        with pytest.raises(OSError, match="Cannot open"), self.peer("d"):
            pytest.fail("A retired voter reopened")

        self.entries["a"].clear()
        with self.peer() as reopened:
            self.advance(reopened)
            assert reopened.status.leader_ready
            assert [entry.data for entry in self.entries["a"]] == [
                b"Steve",
                b"Shirley",
            ]
            with pytest.raises(ValueError):
                reopened.check_change(change)

    def test_stale_approval_and_canceled_attempt(self) -> None:
        with pytest.raises(ValueError):
            self.peer("b", ["b"], join_as_learner=True)
        rejects("True or False", self.peer, "b", join_as_learner=1)
        with self.peer("b", join_as_learner=True) as b:
            self.advance(b)
            assert not b.status.leader_ready
            with pytest.raises(raft.NotLeaderError):
                b.read_membership(b.status.term)

        with self.peer(bootstrap=["a"]) as a, self.peer("b") as b:
            self.advance(a)
            term = a.status.term
            read = a.read_membership(term)
            start = a.check_membership(read)
            assert start is not None
            with pytest.raises(ValueError):
                b.check_membership(read)
            rejects("approved membership", a.add_voter, "b", read)
            with pytest.raises(ValueError):
                a.remove_voter("a", start)
            with pytest.raises(ValueError):
                a.add_voter("bad\0name", start)
            with pytest.raises(ValueError):
                a.add_voter("a", start)

            for voters in ((), ("a", "a"), ("a",) * 513, ("a\0b",)):
                bad = dataclasses.replace(start, voters=voters)
                with pytest.raises(ValueError):
                    a.add_voter("b", bad)

            bad = dataclasses.replace(start, term=1 << 64)
            with pytest.raises(OverflowError):
                a.add_voter("b", bad)

            for wrong in (
                dataclasses.replace(start, group="other"),
                dataclasses.replace(start, term=term + 1),
                dataclasses.replace(start, voters=("x",)),
                dataclasses.replace(start, configuration_index=1),
            ):
                with pytest.raises(raft.StaleMembershipError):
                    a.add_voter("b", wrong)
            assert a.take_requests() == []

            first = a.add_voter("b", start)
            assert a.check_change(first) is None
            rejects("add_voter or remove_voter", a.check_change, read)
            rejects("result of read_membership", a.check_membership, first)
            rejects("result of begin_read", a.check_read, read)
            with pytest.raises(raft.BusyError):
                a.begin_read(term)
            with pytest.raises(ValueError):
                b.check_change(first)
            with pytest.raises(raft.BusyError):
                a.add_voter("c", start)
            assert a.check_membership(read) == start

            catchup = a.check_membership(a.read_membership(term))
            assert catchup is not None
            assert not catchup.stable
            assert catchup.target == ("a", "b")
            with pytest.raises(raft.StaleMembershipError):
                a.check_membership(read)
            with pytest.raises(raft.StaleMembershipError):
                a.add_voter("c", catchup)

            self.now += 10000
            second = a.add_voter("b", start)
            with pytest.raises(raft.OutcomeUnknownError):
                a.check_change(first)
            added = self.finish(a, {"b": b}, a.check_change, second)
            assert added.position == raft.LogPosition(term, 3)
            with pytest.raises(raft.OutcomeUnknownError):
                a.check_change(first)

            read = a.read_membership(term)
            assert a.check_membership(read) is None
            pair = self.finish(a, {"b": b}, a.check_membership, read)
            removal = a.remove_voter("a", pair)
            pending = a.read_membership(term)
            assert a.check_membership(pending) is None

            self.now += 100
            a.tick()
            self.now += 2000
            a.tick()
            assert not a.status.leader_ready
            with pytest.raises(raft.StaleMembershipError):
                a.check_membership(pending)
            with pytest.raises(raft.OutcomeUnknownError):
                a.check_change(removal)
            with pytest.raises(raft.NotLeaderError):
                a.remove_voter("a", pair)

    def to_b(self, a: raft.Peer) -> raft.Request:
        b, c = a.take_requests()
        assert (b.destination, c.destination) == ("b", "c")
        assert b.number != c.number
        a.complete(c, "c", b"")
        return b

    def exchange(self, a: raft.Peer, b: raft.Peer) -> None:
        call = self.to_b(a)
        with pytest.raises(ValueError):
            b.receive("c", call.data)
        reply = b.receive("a", call.data)
        with pytest.raises(ValueError):
            a.complete(call, "c", reply)
        a.complete(call, "b", reply)
        a.complete(call, "b", reply)

    def test_handoff_and_return(self) -> None:
        voters = ["a", "b"]
        with self.peer("a", voters) as a, self.peer("b", voters) as b:
            peers = {"a": a, "b": b}

            def send(sender: str) -> None:
                source = peers[sender]
                (call,) = source.take_requests()
                target = peers[call.destination]
                reply = target.receive(sender, call.data)
                source.complete(call, call.destination, reply)

            assert a.status.known_leader is None
            self.advance(a)
            for _ in range(3):
                send("a")

            first = a.status
            assert first.known_leader == "a"
            with pytest.raises(raft.NotLeaderError):
                a.transfer_to(first.term - 1, "b")
            with pytest.raises(ValueError):
                a.transfer_to(first.term, "a")
            with pytest.raises(ValueError):
                a.transfer_to(first.term, "b\0c")

            for old, new in [("a", "b"), ("b", "a")]:
                leader = peers[old]
                term = leader.status.term
                leader.transfer_to(term, new)
                assert leader.status.transferring
                with pytest.raises(raft.BusyError):
                    leader.propose(term, b"Steve")

                # Send the handoff, the vote request and the opening entry.
                send(old)
                send(new)
                send(new)
                assert leader.status.known_leader == new
                assert not leader.status.transferring
                assert leader.status.term > term
                assert peers[new].status.leader_ready

            with pytest.raises(raft.NotLeaderError):
                a.propose(first.term, b"Steve")
            assert a.propose(a.status.term, b"Steve").index == 4

    def test_a_read_needs_a_new_reply(self) -> None:
        voters = ["a", "b", "c"]
        with self.peer("a", voters) as a, self.peer("b", voters) as b:
            self.advance(a)
            for _ in range(3):
                self.exchange(a, b)

            term = a.status.term
            position = a.propose(term, b"Steve")
            self.exchange(a, b)
            with pytest.raises(raft.NotLeaderError):
                b.begin_read(term)

            # The reply that committed Steve came before Bob asked.
            query = a.begin_read(term)
            assert not a.check_read(query)
            rejects("result of read_membership", a.check_membership, query)
            with pytest.raises(ValueError):
                b.check_read(query)

            self.exchange(a, b)
            assert a.check_read(query)
            assert self.entries["a"] == [raft.Entry(position, b"Steve")]
            assert a.status.applied == position.index
            with pytest.raises(ValueError):
                a.check_read(query)

            # A new query cannot count the reply for the previous one.
            later = a.begin_read(term)
            assert not a.check_read(later)
            self.now += 10000
            a.tick()
            with pytest.raises(raft.NotLeaderError):
                a.check_read(later)

    def test_late_reply_and_follower_recovery(self) -> None:
        voters = ["a", "b", "c"]
        with self.peer("a", voters) as a, self.peer("b", voters) as b:
            self.advance(a)
            old = self.to_b(a)
            late = b.receive("a", old.data)

        with self.peer() as a, self.peer("b") as b:
            with pytest.raises(ValueError):
                b.receive("a", b"")
            self.advance(a)
            with pytest.raises(ValueError):
                a.complete(old, "b", late)
            bad = dataclasses.replace(old, number=1 << 64)
            with pytest.raises(OverflowError):
                a.complete(bad, "b", late)

            for _ in range(3):
                self.exchange(a, b)
            assert a.status.leader_ready
            position = a.propose(a.status.term, b"Steve")
            assert self.entries["a"] == []
            self.exchange(a, b)

            assert self.entries["a"] == [raft.Entry(position, b"Steve")]
            assert self.entries["b"] == []
            edit = raft.CommitPosition(
                "registry", self.entries["a"][0].position
            )
            assert a.has_applied(edit)
            assert not b.has_applied(edit)

            b.close()
            with self.peer("b") as reopened:
                assert not reopened.has_applied(edit)
                self.advance(a)
                self.exchange(a, reopened)
                assert reopened.has_applied(edit)
                assert self.entries["b"] == self.entries["a"]


@pytest.mark.skipif(LIVE, reason="SDK includes live voters")
def test_missing_library() -> None:
    with pytest.raises(ImportError, match="QUORUMKIT_BUILD_RAFT_PEER=ON"):
        raft.Peer("registry", "a", "unused", apply=print)
