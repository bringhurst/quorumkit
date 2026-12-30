"""Which host can restart after the archive checks its disk?"""

from pathlib import Path

import pytest
from offline import check_gaps, replay

# Copy 40 replaces 10 on a fourth host. The seal contains a zero byte.
# Each round reads the disks again after the directory revision changes.
START = [
    "copies 7 0 4 3 42 0 255",
    "member 10 1",
    "member 20 2",
    "member 30 3",
    "inventory 4 40 4 42 0 255",
    "publish 4 40 4",
]


def inspect(revision: int, host: int) -> str:
    return f"inventory {revision} {10 * host} {host} 42 0 255"


def survivors(revision: int) -> list[str]:
    return [inspect(revision, host) for host in (2, 3, 4)]


RETIRED = [*START, *survivors(5), "retire 5 10 1"]
READY = [*RETIRED, *survivors(6)]
DELETE = "delete 6 10 1 0 0"


def number(rows: list[str]) -> list[str]:
    return [f"{n} {row}" for n, row in enumerate([*rows, "end"], start=1)]


@pytest.mark.parametrize("host", [2, 3, 4])
@pytest.mark.parametrize("revision", [5, 6])
def test_outage(tmp_path: Path, host: int, revision: int) -> None:
    # Restart just before the decision. Every report except this host's
    # is still good. A second answer from its neighbor cannot fill the gap.
    path = tmp_path / "repair.events"
    start = START if revision == 5 else RETIRED
    rows = [*start, *survivors(revision), f"down {host}", f"up {host}"]
    rest = ["retire 5 10 1", *survivors(6)] if revision == 5 else []
    other = 3 if host == 2 else 2
    bad = number([*rows, inspect(revision, other), *rest, DELETE])
    action = "retirement" if revision == 5 else "deletion"
    replay(path, bad, 1, f"event {len(rows) + 2}: unsafe {action}")

    good = number([*rows, inspect(revision, host), *rest, DELETE])
    replay(path, good, 0, "ok")


def test_missing_inventory(tmp_path: Path) -> None:
    # Losing a row from the recorder leaves the next number unchanged.
    rows = [*READY, "down 2", "up 2", inspect(6, 2), DELETE]
    check_gaps(tmp_path / "gap.events", number(rows))


def test_lost_host(tmp_path: Path) -> None:
    # Losing the retiring host does not cost a survivor. It must be back
    # before the recorder can claim its file was actually unlinked.
    path = tmp_path / "lost.events"
    rows = [*START, "down 1", *survivors(5), "retire 5 10 1", *survivors(6)]
    replay(path, number([*rows, DELETE]), 1, "event 15: wrong deletion target")
    replay(path, number([*rows, "up 1", DELETE]), 0, "ok")


def test_quiet_handoff(tmp_path: Path) -> None:
    # The old writer once led in term 90. The new group starts at one.
    # The two grants must never coexist, even when neither group writes.
    path = tmp_path / "owners.events"
    grants = ["owners", "grant 1042 7 2 90"]
    move = "8 1042 7 2 90 9 3 1"
    actions = [f"{op} {move}" for op in ("retire", "publish", "activate")]
    quiet = [*grants, *actions]
    replay(path, number(quiet), 0, "ok")
    replay(
        path, number([*grants, "grant 1042 9 3 1"]), 1, "event 3: two writers"
    )

    current = number([*quiet, "accept 1042 9 3 1"])
    replay(path, current, 0, "ok")
    check_gaps(path, current)
    late = number([*quiet, "accept 1042 7 2 90"])
    replay(path, late, 1, "event 6: write without authority")
