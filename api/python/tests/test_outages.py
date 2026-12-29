"""Can we lose another voter while moving C's vote to D?"""

import itertools

import pytest
from invalid import rejects

from quorumkit.raft import Voters


def test_c_is_down_while_d_joins() -> None:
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


def test_only_one_name_appears_on_both_lists() -> None:
    before = ["Aa", "b", "鵝"]
    after = ["鵝", "BB", "d"]
    joint = Voters(iter(after), old_voters=before)
    before.clear()
    after.clear()

    assert not joint.can_lose(["鵝", "Aa", "Aa", "other"], 0)
    assert not joint.can_lose(["鵝", "BB", "BB", "other"], 0)
    assert joint.can_lose({"鵝", "Aa", "BB"}, 0)
    assert not joint.can_lose({"鵝", "Aa", "BB"}, 1)
    assert joint.can_lose(iter(["b", "BB", "d", "Aa"]), 0)


def test_two_full_lists() -> None:
    both = [str(i) for i in range(1024)]
    joint = Voters(both[512:], old_voters=both[:512])

    assert joint.can_lose(both, 255)
    assert not joint.can_lose(both, 256)
    assert not joint.can_lose(both[1:], 255)
    assert not joint.can_lose(both[:-1], 255)


def test_one_voter_and_loss_limits() -> None:
    name = "鵝" * 85 + "a"
    one = Voters([name])

    assert one.can_lose([name], 0)
    assert not one.can_lose([], 0)
    assert not one.can_lose([name], (1 << 64) - 1)
    for count in (-1, 1 << 64):
        with pytest.raises(OverflowError):
            one.can_lose([name], count)


@pytest.mark.parametrize("count", [True, 0.5])
def test_reject_non_integer_loss_count(count: object) -> None:
    rejects("Expected an integer", Voters(["a"]).can_lose, ["a"], count)


def test_reject_invalid_lists_before_counting() -> None:
    for bad in ([], ["a", "a"], [""], ["a\0"], ["鵝" * 86], ["b" * 257]):
        with pytest.raises(ValueError):
            Voters(bad)
        with pytest.raises(ValueError):
            Voters(["a"], old_voters=bad)

    with pytest.raises(ValueError):
        Voters(map(str, itertools.count()))


@pytest.mark.parametrize("names", ["ab", [1]])
def test_reject_wrong_roster_type(names: object) -> None:
    rejects("voter name", Voters, names)
    rejects("voter name", Voters, ["a"], old_voters=names)
    rejects("voter name", Voters(["a"]).can_lose, names, 0)
