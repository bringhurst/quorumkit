"""Can the front desk read request 42 after the archive closes its log?"""

import subprocess
from dataclasses import dataclass
from pathlib import Path

import pytest
from offline import check_gaps, replay
from search import ROOT

BUILD = ROOT / ".lake/build/smoke-cmake"


@dataclass(frozen=True, slots=True)
class Event:
    number: int
    kind: str
    args: tuple[int, ...]

    @classmethod
    def parse(cls, line: str) -> "Event":
        number, kind, *fields = line.split()
        return cls(int(number), kind, tuple(map(int, fields)))


@pytest.fixture(scope="module")
def recording() -> list[str]:
    run = subprocess.run(
        [BUILD / "lost_reply"], capture_output=True, text=True, check=True
    )
    assert run.stderr == "ok\n"
    return run.stdout.splitlines()


def test_model(recording: list[str]) -> None:
    model = subprocess.check_output(
        [
            "lake",
            "env",
            "lean",
            "-DwarningAsError=true",
            "--run",
            "lean/examples/segmented-log/LostReply.lean",
        ],
        text=True,
        cwd=ROOT,
    )

    # Compare in order so pytest identifies the first different event.
    for number, (host, rule) in enumerate(
        zip(recording, model.splitlines(), strict=True), start=1
    ):
        actual = Event.parse(host)
        assert actual.number == number
        assert actual == Event.parse(rule)


def test_consumer(recording: list[str]) -> None:
    # Reconstruct the disk images from flushes. Neither the producer's
    # saved result nor the read rows can add bytes to a replica here.
    disks: dict[tuple[int, int], list[tuple[int, bytes]]] = {}
    replies: dict[int, list[int]] = {}
    reads: list[bytes] = []
    copies = {0: [1, 2, 3], 1: [2, 3, 4]}
    for line in recording:
        event = Event.parse(line)
        match event.kind:
            case "flush":
                segment, peer, count, key, *data = event.args
                image = disks.setdefault((segment, peer), [])
                image.append((key, bytes(data)))
                assert len(image) == count
            case "commit":
                segment, count = event.args
                images = [disks[segment, peer] for peer in copies[segment]]
                assert all(len(image) == count for image in images)
                assert all(image == images[0] for image in images)
            case "reply":
                key, log, offset = event.args
                assert log == 7
                replies.setdefault(key, []).append(offset)
            case "record":
                offset, key, *data = event.args
                # The archive serves the old segment. The front desk
                # starts at offset two on the successor.
                history = disks[0, 3] + disks[1, 2]
                assert history[offset] == (key, bytes(data))
                reads.append(bytes(data))
            case _:
                # The model comparison checks the remaining control events.
                continue

    assert replies == {41: [0], 42: [1], 43: [2]}
    assert reads == [b"*\x00\xff", b"+", b"+"]


def test_missing_evidence(tmp_path: Path, recording: list[str]) -> None:
    check_gaps(tmp_path / "gap.events", recording)


@pytest.mark.parametrize(
    ("change", "reason"),
    [
        ("15 flush 0 1 2 42 42 0 254", "flush changed bytes"),
        ("28 report 8 0 2 2", "report without fence"),
        ("29 link 8 2 1 1 2 2 3 4", "successor before seal"),
        ("30 link 8 1 1 1 2 2 3 4", "changed successor"),
        ("34 call 11 1 42 42 0 254", "request changed bytes"),
        ("35 reply 42 7 2", "reply changed position"),
        ("37 issue 0 1 1 2", "stale route"),
        ("47 barrier 0 2", "stale barrier"),
        ("49 record 1 42 42 0 254", "record disagrees"),
        ("51 expire 0 3", "expired a gap"),
        ("52 expired 7 1 3", "wrong log start"),
    ],
)
def test_first_conflict(
    tmp_path: Path, recording: list[str], change: str, reason: str
) -> None:
    lines = recording.copy()
    event = Event.parse(change)
    lines[event.number - 1] = change

    replay(
        tmp_path / "conflict.events",
        lines[: event.number] + [f"{event.number + 1} end"],
        1,
        f"event {event.number}: {reason}",
    )


@pytest.mark.parametrize("cut", range(5))
def test_roll_recovery(tmp_path: Path, recording: list[str], cut: int) -> None:
    # Crash after the intent, the fence, the report, the seal or the link.
    # Only the coordinator's inbox vanishes. Keep the same caller rows
    # after activation so each recovered roll has to serve the same bytes.
    path = tmp_path / "roll.events"
    rows = [line.split(" ", 1)[1] for line in recording]
    fence, report, seal, link = (rows[i] for i in (24, 27, 28, 29))
    steps = [fence, report, seal, link]
    before = [*rows[:24], *steps[:cut], "crash 8", "recover 8"]

    def numbered(tail: list[str]) -> list[str]:
        return [f"{n} {row}" for n, row in enumerate([*before, *tail], start=1)]

    if cut == 0:
        replay(
            path,
            numbered([report, "end"]),
            1,
            "event 27: report without fence",
        )
    if cut in (1, 2):
        replay(
            path,
            numbered([seal, "end"]),
            1,
            f"event {len(before) + 1}: seal without a current report",
        )

    # Once the seal commits, recovery can link the successor without
    # collecting reports again. Until then it must ask the archive.
    resume = 1 if cut == 2 else cut
    recovered = numbered([*steps[resume:], *rows[30:]])
    replay(path, recovered, 0, "ok")


def test_duplicate_ack(tmp_path: Path, recording: list[str]) -> None:
    # A second ACK from the north office is legal. The next event tells
    # us whether the archive sent an early ACK or the writer skipped it.
    no_flush = recording[:18] + ["19 ack 0 1 2"]
    replay(
        tmp_path / "early.events",
        no_flush + ["20 ack 0 3 2", "21 end"],
        1,
        "event 20: ACK without flush",
    )
    replay(
        tmp_path / "skipped.events",
        no_flush + ["20 commit 0 2", "21 end"],
        1,
        "event 20: missing ACK from replica 3",
    )
