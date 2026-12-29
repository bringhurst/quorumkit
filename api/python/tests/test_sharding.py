"""Check ring boundaries and the limits of the unsigned fields."""

import pytest
from invalid import rejects

from quorumkit.sharding import Range, Ring, Row

SIZE = 1 << 64
LAST = SIZE - 1


def test_ranges() -> None:
    all_keys = Range(0, 0)
    assert all_keys.width == SIZE
    assert Range.partition(1, 0) == all_keys
    assert Range.partition(SIZE, LAST) == Range(LAST, 0)
    assert Range.partition(3, 0).width == SIZE // 3 + 1

    across = Range(LAST, 1)
    assert 0 in across
    assert LAST in across
    assert 1 not in across
    assert across.width == 2
    assert across.within(all_keys)
    assert not all_keys.within(across)

    left, right = across.split(0)
    assert not left.overlaps(right)
    assert left.join(right) == across
    with pytest.raises(ValueError):
        across.split(1)
    with pytest.raises(ValueError):
        across.join(left)


def test_lookup() -> None:
    a, b, c = [
        Row(Range(0, 4), 7, 1),
        Row(Range(4, 8), 8, 1),
        Row(Range(8, 0), LAST, 2),
    ]
    rows = [b, c, a]
    with Ring(rows) as ring:
        rows.clear()
        assert ring.lookup(4) == b
        assert ring.lookup(0) == a
        assert ring.lookup(LAST) == c
        hits = ring.overlaps(Range(6, 10))

    ring.close()
    assert hits == [c, b]
    with pytest.raises(RuntimeError):
        ring.lookup(0)
    with pytest.raises(RuntimeError):
        ring.overlaps(Range(6, 10))

    d = Row(Range(8, 12), 9, 2)
    with Ring([a, d], require_complete=False) as cache:
        assert cache.lookup(6) is None
        assert cache.overlaps(Range(10, 0)) == [d]
    with Ring([], require_complete=False) as cache:
        assert cache.lookup(0) is None
    with pytest.raises(ValueError):
        Ring([a, d])
    with pytest.raises(ValueError):
        Ring([c, d], require_complete=False)

    full = Row(Range(0, 0), 7, 1)
    with Ring([full]) as ring:
        assert ring.lookup(0) == full


def test_limits() -> None:
    all_keys = Range(0, 0)
    for bad in [-1, SIZE, SIZE + 1]:
        with pytest.raises(OverflowError):
            Range(bad, 0)
        with pytest.raises(OverflowError):
            Row(all_keys, 0, bad)
        with pytest.raises(OverflowError):
            Range.partition(SIZE, bad)
        with pytest.raises(OverflowError):
            all_keys.split(bad)

    for count in [0, -1, SIZE + 1]:
        with pytest.raises(ValueError):
            Range.partition(count, 0)
    with pytest.raises(IndexError):
        Range.partition(3, 3)
    with pytest.raises(TypeError):
        Range.partition(True, 0)
    with pytest.raises(TypeError):
        Row(all_keys, False, 1)


@pytest.mark.parametrize("start", [1.5, False, "0", None])
def test_reject_non_integer_endpoints(start: object) -> None:
    rejects("Expected an integer", Range, start, 0)
