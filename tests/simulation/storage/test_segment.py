"""Can we replay the two shortest failures and spot a changed disk?"""

from pathlib import Path

import pytest
from segment import check, replay, search

CASE = (
    Path(__file__)
    .with_name("seal.case")
    .read_text(encoding="ascii")
    .splitlines()
)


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
