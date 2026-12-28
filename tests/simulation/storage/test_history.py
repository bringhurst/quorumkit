"""Which event first breaks the receipt or ownership contract?"""

import unittest
from pathlib import Path

from history import check

TRACE = Path(__file__).with_name("retry.case").read_text().splitlines()


class HistoryTest(unittest.TestCase):
    def test_retry_after_move(self):
        book = check(TRACE)
        self.assertEqual(book.owners, {14: ("east", 2)})
        self.assertEqual(book.orders, {1: (14, b"Steve"), 2: (14, b"Bo")})
        self.assertEqual(book.records, {(4, 0): 1, (4, 1): 2})
        self.assertEqual(book.issued, {1: (4, 0), 2: (4, 1)})
        self.assertEqual(book.replies, 3)

    def test_each_prefix_is_safe(self):
        for end in range(1, len(TRACE) + 1):
            check(TRACE[:end])

    def test_first_bad_event(self):
        cases = [
            (2, "0 own 14 east 2", "two owners"),
            (2, "0 retire 14 west 2", "wrong retirement"),
            (3, "1 issue 1 4 0", "receipt without a matching sale"),
            (3, "1 record 1 14 00 west 1 4 0", "wrong sale"),
            (4, "2 reply 1 4 0", "unknown receipt"),
            (5, "2 issue 1 4 0", "duplicate receipt"),
            (7, "5 record 2 14 426f west 1 4 0", "position reused"),
            (10, "6 own 14 west 1", "retired generation"),
            (11, "7 record 2 14 426f west 1 4 2", "write without authority"),
            (11, "7 record 2 14 426f east 1 4 2", "write without authority"),
            (12, "8 record 2 14 426f east 2 5 0", "second charge"),
            (12, "8 order 2 14 00", "order number reused"),
            (12, "8 reply 2 5 0", "unknown receipt"),
            (12, "8 issue 2 4 1", "duplicate receipt"),
            (12, "8 own 16 east 2", "key outside the ring"),
            (12, "0 reply 2 4 1", "time went backwards"),
            (12, "8 route 14 west 1", "unknown event"),
        ]

        for end, event, reason in cases:
            message = f"^line {end + 1}: {reason}:"
            with self.subTest(event=event), self.assertRaisesRegex(ValueError, message):
                check([*TRACE[:end], event, "broken"])

    def test_header(self):
        for header in ("", "shop0 16", "shop1 0", "shop1 -1", "shop1 16 extra"):
            with self.assertRaises(ValueError):
                check([header])


if __name__ == "__main__":
    unittest.main()
