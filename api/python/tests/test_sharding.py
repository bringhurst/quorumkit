"""Check ring boundaries and the limits of the unsigned fields."""

import copy
import ctypes
import gc

import pytest
from invalid import rejects

from quorumkit import _sharding as native
from quorumkit.sharding import Range, Ring, Route, Row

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


def test_one_owner_per_index() -> None:
    row = Row(Range(0, 0), 7, 1)
    with Ring([row]) as ring:
        with pytest.raises(TypeError, match="cannot be copied"):
            copy.copy(ring)
        with pytest.raises(TypeError, match="cannot be copied"):
            copy.deepcopy(ring)
        with pytest.raises(RuntimeError, match="new ring"):
            Ring.__init__(ring, [row])
        assert ring.lookup(LAST) == row


def test_interrupted_open(monkeypatch: pytest.MonkeyPatch) -> None:
    create, destroy = native.create, native.destroy
    released: list[int | None] = []

    def interrupt(
        rows: object, count: int, complete: bool, out: ctypes.c_void_p
    ) -> None:
        assert create(rows, count, complete, out) == 0
        raise KeyboardInterrupt

    def release(handle: ctypes.c_void_p) -> None:
        released.append(handle.value)
        destroy(handle)

    monkeypatch.setattr(native, "create", interrupt)
    monkeypatch.setattr(native, "destroy", release)
    with pytest.raises(KeyboardInterrupt):
        Ring([Row(Range(0, 0), 7, 1)])

    # The interruption came after C filled the slot. No caller got a
    # ring to close. Its finalizer still owns that one allocation.
    gc.collect()
    assert len(released) == 1 and released[0] is not None


def test_handoff() -> None:
    old = Row(Range(1042, 1046), 7, 2)
    neighbor = Row(Range(1046, 0), 9, 2)
    delayed = old.at_term(90)
    assert old.allows(1042, delayed, term=90, retired=False)
    assert not old.allows(1042, delayed, term=90, retired=True)

    with Ring([old, neighbor], require_complete=False) as prior:
        with pytest.raises(ValueError, match="Stale"):
            prior.reassign(old, 9, 2)
        with pytest.raises(OverflowError):
            prior.reassign(old, 9, SIZE)

        changed = prior.reassign(old, 9, 3)
        assert prior.lookup(1042) == old

    with changed:
        owner = changed.lookup(1042)
        assert owner == Row(old.range, 9, 3)
        assert changed.lookup(1041) is None
        assert changed.lookup(1046) == neighbor
        with pytest.raises(ValueError, match="Stale"):
            changed.reassign(old, 5, 4)

    # Both the old route and a request for the neighboring range fail.
    now = owner.at_term(1)
    assert now == Route(9, 3, 1)
    assert owner.allows(1042, now, term=1, retired=False)
    assert not owner.allows(1042, delayed, term=1, retired=False)
    assert not owner.allows(1046, now, term=1, retired=False)
    assert not owner.allows(1042, now, term=2, retired=False)
    with pytest.raises(OverflowError):
        owner.at_term(SIZE)
    rejects("boolean for retired", owner.allows, 1042, now, term=1, retired=0)

    with pytest.raises(RuntimeError, match="closed"):
        changed.reassign(owner, 7, 4)


def test_split_and_merge() -> None:
    old = Row(Range(0, 0), 7, 2)
    left = Row(Range(0, 1 << 63), 7, 3)
    right = Row(Range(1 << 63, 0), 9, 4)
    parent = Row(old.range, 7, 6)

    with Ring([old]) as ring, ring.split(old, left, right) as halves:
        assert ring.lookup(LAST) == old
        assert halves.lookup((1 << 63) - 1) == left
        assert halves.lookup(1 << 63) == right
        assert halves.overlaps(old.range) == [right, left]
        rejects("three rows", ring.split, old, left, None)
        rejects("three rows", halves.merge, 1, right, parent)

        # Moving one half invalidates a merge approved against the old pair.
        with halves.reassign(right, 8, 5) as moved:
            with pytest.raises(ValueError, match="Stale assignment"):
                moved.merge(left, right, parent)
            current = moved.lookup(LAST)
            assert current is not None
            merged = moved.merge(left, current, parent)

    with merged:
        assert merged.lookup(0) == merged.lookup(LAST) == parent
        assert not parent.allows(0, old.at_term(90), term=90, retired=False)
    with pytest.raises(RuntimeError, match="closed"):
        halves.merge(left, right, parent)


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
