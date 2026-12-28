"""Can C catch up once A and B have spent both gossip attempts?"""

import subprocess
import unittest

from search import ROOT

CURRENT = "9:8:0,10:3:3,11:0:0"
OLD = "9:7:2,10:3:0"


class ExchangeTest(unittest.TestCase):
    def test_partition(self):
        trace = subprocess.check_output(
            [
                "lake",
                "env",
                "lean",
                "-DwarningAsError=true",
                "--run",
                "lean/examples/swim/Exchange.lean",
                "--trace",
            ],
            cwd=ROOT,
            text=True,
        )
        lines = iter(trace.splitlines())

        # A and B each send three rows, C sends two. C gets three
        # replacements on tick 6 and sends them in the next two ticks.
        for mode in ("gossip", "exchange"):
            rows = [8, 8, 0, 0, 0, 0, 0, 0, 0]
            if mode == "exchange":
                rows = [11, 8, 5, 0, 6, 0, 5, 3, 9]

            total = attempts = 0
            for tick, sent in enumerate(rows):
                total += 3 * 55 + 17 * sent
                stale = mode == "gossip" or tick < 6
                attempts += stale and tick >= 3
                returning = OLD if stale else CURRENT
                self.assertEqual(
                    next(lines),
                    f"{mode} {tick} {total} {attempts} {CURRENT} {CURRENT} {returning}",
                )

            delay = "still stale" if mode == "gossip" else "3 ticks"
            self.assertEqual(
                next(lines), f"{mode}: {delay}, {total} bytes, {attempts} false repairs"
            )

        self.assertEqual(list(lines), [])


if __name__ == "__main__":
    unittest.main()
