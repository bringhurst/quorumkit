"""Can Bob trust a short list? Try the same replies as tests/c/abd/sign.c."""

import concurrent.futures
import itertools

import pytest
from invalid import rejects

from quorumkit import abd


class TestSign:
    def setup_method(self) -> None:
        self.boards = abd.Group(3, 2, 2)
        self.bob = abd.Request(1, 1)
        self.steve = self.boards.successor(0, 0, abd.INITIAL)

    def test_freeze_name_through_write_back(self) -> None:
        doors = {1: (abd.INITIAL, b"Gale"), 2: (self.steve, b"Steve\0")}
        reports = [
            abd.Report(peer, self.bob, tag) for peer, (tag, _) in doors.items()
        ]
        assert self.boards.select(self.bob, []) is None
        assert self.boards.select(self.bob, reports[:1]) is None

        for order in itertools.permutations(reports):
            assert self.boards.select(self.bob, order) == 2

        shirley = self.boards.successor(1, 0, self.steve)
        assert shirley == abd.Tag(2, 1)
        copies = [
            abd.Ack(2, self.bob, self.steve, self.steve),
            abd.Ack(1, self.bob, self.steve, shirley),
        ]
        assert not self.boards.acknowledged(self.bob, self.steve, [])
        assert not self.boards.acknowledged(self.bob, self.steve, copies[:1])
        assert self.boards.acknowledged(self.bob, self.steve, copies)

    def test_short_batches(self) -> None:
        group = abd.Group(5, 3, 3)
        late = abd.Request(1, 2)
        report = abd.Report(2, self.bob, self.steve)
        ack = abd.Ack(2, self.bob, self.steve, self.steve)

        with pytest.raises(ValueError):
            group.select(late, [report])
        with pytest.raises(ValueError):
            group.select(self.bob, [report, report])
        with pytest.raises(ValueError):
            group.acknowledged(late, self.steve, [ack])
        with pytest.raises(ValueError):
            group.acknowledged(self.bob, self.steve, [ack, ack])
        with pytest.raises(ValueError):
            group.acknowledged(self.bob, abd.INITIAL, [ack])

        stale = abd.Ack(2, self.bob, self.steve, abd.INITIAL)
        with pytest.raises(ValueError):
            group.acknowledged(self.bob, self.steve, [stale])

    def test_one_extra_row_stops_an_iterator(self) -> None:
        rows = (abd.Report(peer, self.bob, self.steve) for peer in range(5))
        with pytest.raises(ValueError):
            self.boards.select(self.bob, rows)
        assert next(rows).peer == 4

    def test_same_tag_requires_same_bytes(self) -> None:
        replace = self.boards.should_replace
        assert replace(abd.INITIAL, self.steve, False)
        assert not replace(self.steve, abd.INITIAL, False)
        assert not replace(self.steve, self.steve, True)
        with pytest.raises(abd.ConflictError):
            replace(self.steve, self.steve, False)

    @pytest.mark.parametrize("same_bytes", ["false", 0, None])
    def test_equality_requires_a_boolean(self, same_bytes: object) -> None:
        rejects(
            "boolean byte comparison",
            self.boards.should_replace,
            self.steve,
            self.steve,
            same_bytes,
        )

    def test_last_peer_and_last_counter(self) -> None:
        with pytest.raises(ValueError):
            abd.Group(5, 3, 2)
        with pytest.raises(ValueError):
            abd.Group(65, 33, 33)

        group = abd.Group(64, 64, 1)
        reports = [
            abd.Report(peer, self.bob, abd.Tag(1, peer))
            for peer in reversed(range(64))
        ]
        assert group.select(self.bob, reports) == 63

        last = (1 << 63) - 1
        saved = group.successor(63, last - 1, self.steve)
        assert saved == abd.Tag(last, 63)
        with pytest.raises(OverflowError):
            group.successor(0, 0, saved)
        with pytest.raises(OverflowError):
            group.successor(0, last, abd.INITIAL)
        with pytest.raises(ValueError):
            group.successor(64, 0, abd.INITIAL)

    def test_no_integer_wrap(self) -> None:
        for value in (-1, 1 << 64, (1 << 64) + 1):
            with pytest.raises(OverflowError):
                abd.Group(value, 1, 1)
            with pytest.raises(OverflowError):
                self.boards.successor(0, value, abd.INITIAL)
            with pytest.raises(OverflowError):
                self.boards.select(abd.Request(1, value), [])

            rows = [abd.Report(value, self.bob, self.steve)]
            with pytest.raises(OverflowError):
                self.boards.select(self.bob, rows)
            with pytest.raises(OverflowError):
                self.boards.successor(0, 0, abd.Tag(value, 0))

    @pytest.mark.parametrize("value", [True, 1.0, "1"])
    def test_reject_non_integer_writer(self, value: object) -> None:
        rejects(
            "Expected an integer", self.boards.successor, value, 0, abd.INITIAL
        )

    def test_workers_share_the_group(self) -> None:
        with concurrent.futures.ThreadPoolExecutor(max_workers=4) as pool:
            tags = pool.map(
                lambda n: self.boards.successor(1, n, abd.INITIAL), range(50)
            )

        assert list(tags) == [abd.Tag(n + 1, 1) for n in range(50)]
