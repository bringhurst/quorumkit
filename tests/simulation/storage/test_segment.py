"""Can we replay the two shortest failures and spot a changed disk?"""

import unittest
from pathlib import Path

from segment import check, replay, search

CASE = Path(__file__).with_name("seal.case").read_text(encoding="ascii").splitlines()


class SegmentTest(unittest.TestCase):
    def test_all_deliveries(self):
        safe = search("all")
        self.assertIn(CASE[1], safe)

        for index, rule in enumerate(("two", "early"), 2):
            rows = search(rule)
            first = next(row for row in rows if check(row) != "ok")
            self.assertEqual(first, CASE[index])

    def test_replay(self):
        self.assertEqual(replay(CASE), CASE[2:])

        bad = CASE.copy()
        bad[1] = bad[1].replace("41,42", "41", 1)
        with self.assertRaisesRegex(ValueError, "line 2:"):
            replay(bad)

        bad[1] = CASE[1].replace("report c", "report c c")
        with self.assertRaisesRegex(ValueError, "unexpected c:"):
            replay(bad)


if __name__ == "__main__":
    unittest.main()
