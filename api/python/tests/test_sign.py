"""Can Bo trust a short list? Try the same replies as tests/c/abd/sign.c."""

import concurrent.futures
import itertools
import unittest

from quorumkit import abd


class SignTest(unittest.TestCase):
    def setUp(self):
        self.shop = abd.Group(3, 2, 2)
        self.bo = abd.Request(1, 1)
        self.steve = self.shop.successor(0, 0, abd.INITIAL)

    def test_freeze_name_through_write_back(self):
        doors = {1: (abd.INITIAL, b"Moon"), 2: (self.steve, b"Steve\0")}
        reports = [
            abd.Report(peer, self.bo, tag) for peer, (tag, _) in doors.items()
        ]
        self.assertIsNone(self.shop.select(self.bo, []))
        self.assertIsNone(self.shop.select(self.bo, reports[:1]))

        for order in itertools.permutations(reports):
            self.assertEqual(self.shop.select(self.bo, order), 2)

        shirley = self.shop.successor(1, 0, self.steve)
        self.assertEqual(shirley, abd.Tag(2, 1))
        copies = [
            abd.Ack(2, self.bo, self.steve, self.steve),
            abd.Ack(1, self.bo, self.steve, shirley),
        ]
        self.assertFalse(self.shop.acknowledged(self.bo, self.steve, []))
        self.assertFalse(
            self.shop.acknowledged(self.bo, self.steve, copies[:1])
        )
        self.assertTrue(self.shop.acknowledged(self.bo, self.steve, copies))

    def test_short_batches(self):
        group = abd.Group(5, 3, 3)
        late = abd.Request(1, 2)
        report = abd.Report(2, self.bo, self.steve)
        ack = abd.Ack(2, self.bo, self.steve, self.steve)

        self.assertRaises(ValueError, group.select, late, [report])
        self.assertRaises(ValueError, group.select, self.bo, [report, report])
        self.assertRaises(
            ValueError, group.acknowledged, late, self.steve, [ack]
        )
        self.assertRaises(
            ValueError, group.acknowledged, self.bo, self.steve, [ack, ack]
        )
        self.assertRaises(
            ValueError, group.acknowledged, self.bo, abd.INITIAL, [ack]
        )

        stale = abd.Ack(2, self.bo, self.steve, abd.INITIAL)
        self.assertRaises(
            ValueError, group.acknowledged, self.bo, self.steve, [stale]
        )

    def test_one_extra_row_stops_an_iterator(self):
        rows = (abd.Report(peer, self.bo, self.steve) for peer in range(5))
        self.assertRaises(ValueError, self.shop.select, self.bo, rows)
        self.assertEqual(next(rows).peer, 4)

    def test_same_tag_requires_same_bytes(self):
        replace = self.shop.should_replace
        self.assertTrue(replace(abd.INITIAL, self.steve, False))
        self.assertFalse(replace(self.steve, abd.INITIAL, False))
        self.assertFalse(replace(self.steve, self.steve, True))
        self.assertRaises(
            abd.ConflictError, replace, self.steve, self.steve, False
        )
        self.assertRaises(TypeError, replace, self.steve, self.steve, "false")

    def test_last_peer_and_last_counter(self):
        self.assertRaises(ValueError, abd.Group, 5, 3, 2)
        self.assertRaises(ValueError, abd.Group, 65, 33, 33)

        group = abd.Group(64, 64, 1)
        reports = [
            abd.Report(peer, self.bo, abd.Tag(1, peer))
            for peer in reversed(range(64))
        ]
        self.assertEqual(group.select(self.bo, reports), 63)

        last = (1 << 63) - 1
        saved = group.successor(63, last - 1, self.steve)
        self.assertEqual(saved, abd.Tag(last, 63))
        self.assertRaises(OverflowError, group.successor, 0, 0, saved)
        self.assertRaises(OverflowError, group.successor, 0, last, abd.INITIAL)
        self.assertRaises(ValueError, group.successor, 64, 0, abd.INITIAL)

    def test_no_integer_wrap(self):
        for value in (-1, 1 << 64, (1 << 64) + 1):
            self.assertRaises(OverflowError, abd.Group, value, 1, 1)
            self.assertRaises(
                OverflowError, self.shop.successor, 0, value, abd.INITIAL
            )
            self.assertRaises(
                OverflowError, self.shop.select, abd.Request(1, value), []
            )

            rows = [abd.Report(value, self.bo, self.steve)]
            self.assertRaises(OverflowError, self.shop.select, self.bo, rows)
            self.assertRaises(
                OverflowError, self.shop.successor, 0, 0, abd.Tag(value, 0)
            )

        for value in (True, 1.0, "1"):
            self.assertRaises(
                TypeError, self.shop.successor, value, 0, abd.INITIAL
            )

    def test_workers_share_the_group(self):
        with concurrent.futures.ThreadPoolExecutor(max_workers=4) as pool:
            tags = pool.map(
                lambda n: self.shop.successor(1, n, abd.INITIAL), range(50)
            )

        self.assertEqual(list(tags), [abd.Tag(n + 1, 1) for n in range(50)])
