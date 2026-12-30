"""Can we replay the two shortest failures and spot a changed disk?"""

from pathlib import Path

import pytest
from segment import check, replay, schedule, search

CASE = (
    Path(__file__)
    .with_name("seal.case")
    .read_text(encoding="ascii")
    .splitlines()
)


def test_edge_coverage() -> None:
    for rule, states, transitions in (
        ("all", 972, 3546),
        ("two", 972, 3546),
        ("early", 1026, 3789),
    ):
        paths, counts = schedule(rule)
        assert (
            counts == f"{rule}: {states} states, {transitions} transitions, "
            "depth 13, 3 terminals, 0 cutoffs"
        )
        assert paths[0] == rule
        assert len(set(paths)) == transitions + 1

        # These deliveries reach one state. Both replies need a check.
        assert f"{rule} A B" in paths
        assert f"{rule} B A" in paths


@pytest.mark.parametrize(
    "path",
    ["all a", "two C crash flush", "all C stop report flush", "early seal"],
)
def test_reject_disabled_delivery(path: str) -> None:
    with pytest.raises(ValueError, match="unexpected " + path.split()[-1]):
        schedule("--check", [path])


def test_reject_unknown_rule() -> None:
    with pytest.raises(ValueError, match="Expected all, two or early"):
        schedule("--check", ["unknown A"])


def test_all_deliveries() -> None:
    safe = search("all")
    assert CASE[1] in safe

    for index, rule in enumerate(("two", "early"), 2):
        rows = search(rule)
        first = next(row for row in rows if check(row) != "ok")
        assert first == CASE[index]


def test_replay() -> None:
    assert replay(CASE) == CASE[2:]

    bad = CASE.copy()
    bad[1] = bad[1].replace("41,42", "41", 1)
    with pytest.raises(ValueError, match="line 2:"):
        replay(bad)

    bad[1] = CASE[1].replace("report c", "report c c")
    with pytest.raises(ValueError, match="unexpected c:"):
        replay(bad)
