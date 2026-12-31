"""What evidence does the operator need after compaction?"""

from dataclasses import replace
from itertools import product

import pytest
from invalid import rejects

from quorumkit.history import (
    Agreement,
    Conflict,
    MissingPrefix,
    Reading,
    check_log,
)


def test_compaction() -> None:
    alice = Reading(7, 10, (b"x", b"y"))
    bob = Reading(7, 20, (b"x",))
    assert check_log(alice, bob) == Agreement(1)

    conflict = Conflict(1, 10, 20, b"y", b"z")
    assert check_log(alice, replace(bob, records=(b"x", b"z"))) == conflict

    suffix = Reading(7, 20, (b"z",), base=1)
    assert check_log(alice, suffix) == MissingPrefix(20, 1)
    assert check_log(suffix, alice) == MissingPrefix(20, 1)
    assert check_log(alice, replace(suffix, prior=(b"x",))) == conflict
    assert check_log(
        alice, replace(suffix, prior=(b"x", b"y"))
    ) == MissingPrefix(20, 1)


def test_first_difference() -> None:
    # Slice each history at every possible compaction point. Expect the
    # same answer as comparing the original tuples one record at a time.
    values = (b"", b"\0\xff", b"\0\xfe")
    logs = [row for n in range(3) for row in product(values, repeat=n)]
    for a, b in product(logs, repeat=2):
        expected: Agreement | Conflict = Agreement(min(len(a), len(b)))
        for i in range(min(len(a), len(b))):
            if a[i] != b[i]:
                expected = Conflict(i, 10, 20, a[i], b[i])
                break

        for x, y in product(range(len(a) + 1), range(len(b) + 1)):
            first = Reading(7, 10, a[x:], x, a[:x])
            second = Reading(7, 20, b[y:], y, b[:y])
            assert check_log(first, second) == expected


def test_inputs() -> None:
    last = (1 << 64) - 1
    with pytest.raises(ValueError, match="same log"):
        check_log(Reading(0, 1, ()), Reading(last, 1, ()))
    with pytest.raises(OverflowError):
        Reading(0, 1, (), base=last + 1)

    rejects("integer", Reading, 7, True, ())
    rejects("tuple of byte strings", Reading, 7, 1, [b"Steve"])
    rejects("tuple of byte strings", Reading, 7, 1, ("Steve",))
    rejects("tuple of byte strings", Reading, 7, 1, (), prior=(bytearray(),))
