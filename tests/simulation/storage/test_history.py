"""Which event first breaks the retry or ownership contract?"""

from pathlib import Path

import pytest
from history import check

TRACE = Path(__file__).with_name("retry.case").read_text().splitlines()


def test_retry_after_move() -> None:
    book = check(TRACE)
    assert book.owners == {14: ("east", 2)}
    assert book.requests == {1: (14, b"Steve"), 2: (14, b"Shirley")}
    assert book.records == {(4, 0): 1, (4, 1): 2}
    assert book.issued == {1: (4, 0), 2: (4, 1)}
    assert book.replies == 3


def test_each_prefix_is_safe() -> None:
    for end in range(1, len(TRACE) + 1):
        check(TRACE[:end])


@pytest.mark.parametrize(
    ("end", "event", "reason"),
    [
        (2, "0 own 14 east 2", "two owners"),
        (2, "0 retire 14 west 2", "wrong retirement"),
        (3, "1 issue 1 4 0", "result without a matching charge"),
        (3, "1 record 1 14 00 west 1 4 0", "wrong charge"),
        (4, "2 reply 1 4 0", "reply has no matching result"),
        (5, "2 issue 1 4 0", "result saved twice"),
        (7, "5 record 2 14 536869726c6579 west 1 4 0", "position reused"),
        (10, "6 own 14 west 1", "retired generation"),
        (
            11,
            "7 record 2 14 536869726c6579 west 1 4 2",
            "write without authority",
        ),
        (
            11,
            "7 record 2 14 536869726c6579 east 1 4 2",
            "write without authority",
        ),
        (12, "8 record 2 14 536869726c6579 east 2 5 0", "second charge"),
        (12, "8 request 2 14 00", "request number reused"),
        (12, "8 reply 2 5 0", "reply has no matching result"),
        (12, "8 issue 2 4 1", "result saved twice"),
        (12, "8 own 16 east 2", "key outside the ring"),
        (12, "0 reply 2 4 1", "time went backwards"),
        (12, "8 route 14 west 1", "unknown event"),
    ],
)
def test_first_bad_event(end: int, event: str, reason: str) -> None:
    message = f"^line {end + 1}: {reason}:"
    with pytest.raises(ValueError, match=message):
        check([*TRACE[:end], event, "broken"])


def test_header() -> None:
    for header in ("", "fees0 16", "fees1 0", "fees1 -1", "fees1 16 extra"):
        with pytest.raises(ValueError):
            check([header])
