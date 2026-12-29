"""Can we lose another voter while moving C's vote to D?"""

import itertools

import pytest
from quorumkit.raft import Voters


def test_c_is_down_while_d_joins():
    three = ["a", "b", "c"]
    four = [*three, "d"]
    final = ["a", "b", "d"]

    adding = Voters(four, old_voters=three)
    removing = Voters(final, old_voters=four)
    for joint in (adding, removing):
        assert joint.can_lose(final, 0)
        assert not joint.can_lose(final, 1)
        assert joint.can_lose(four, 1)

    assert Voters(final).can_lose(final, 1)


def test_only_one_name_appears_on_both_lists():
    before = ["Aa", "b", "月"]
    after = ["月", "BB", "d"]
    joint = Voters(iter(after), old_voters=before)
    before.clear()
    after.clear()

    assert not joint.can_lose(["月", "Aa", "Aa", "other"], 0)
    assert not joint.can_lose(["月", "BB", "BB", "other"], 0)
    assert joint.can_lose({"月", "Aa", "BB"}, 0)
    assert not joint.can_lose({"月", "Aa", "BB"}, 1)
    assert joint.can_lose(iter(["b", "BB", "d", "Aa"]), 0)


def test_two_full_lists():
    both = [str(i) for i in range(1024)]
    joint = Voters(both[512:], old_voters=both[:512])

    assert joint.can_lose(both, 255)
    assert not joint.can_lose(both, 256)
    assert not joint.can_lose(both[1:], 255)
    assert not joint.can_lose(both[:-1], 255)


def test_one_voter_and_loss_limits():
    name = "月" * 85 + "a"
    one = Voters([name])

    assert one.can_lose([name], 0)
    assert not one.can_lose([], 0)
    assert not one.can_lose([name], (1 << 64) - 1)
    for count in (-1, 1 << 64):
        with pytest.raises(OverflowError):
            one.can_lose([name], count)
    for count in (True, 0.5):
        with pytest.raises(TypeError):
            one.can_lose([name], count)


def test_reject_invalid_lists_before_counting():
    for bad in ([], ["a", "a"], [""], ["a\0"], ["月" * 86], ["b" * 257]):
        with pytest.raises(ValueError):
            Voters(bad)
        with pytest.raises(ValueError):
            Voters(["a"], old_voters=bad)

    with pytest.raises(ValueError):
        Voters(map(str, itertools.count()))

    for wrong_type in ("ab", [1]):
        with pytest.raises(TypeError):
            Voters(wrong_type)
        with pytest.raises(TypeError):
            Voters(["a"], old_voters=wrong_type)
        with pytest.raises(TypeError):
            Voters(["a"]).can_lose(wrong_type, 0)
