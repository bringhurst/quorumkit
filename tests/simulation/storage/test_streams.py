"""Can the same peak hide a bad admission?"""

import subprocess
import unittest
from pathlib import Path

from streams import replay

ROOT = Path(__file__).resolve().parents[3]


class Admissions(unittest.TestCase):
    def test_disconnect(self):
        trace = subprocess.check_output(
            [
                "lake",
                "env",
                "lean",
                "-DwarningAsError=true",
                "--run",
                "lean/examples/segmented-log/Stream.lean",
                "--policy",
            ],
            text=True,
            cwd=ROOT,
        )
        self.assertEqual(replay(trace.splitlines()), "pass")

        # The peak stays at two. Version 2 has to wait for a slot.
        changed = trace.replace("7 11 1 present", "7 11 2 present")
        self.assertEqual(
            replay(changed.splitlines()), "line 5: A/11 got accept, expected busy"
        )

        omitted = trace.replace("disconnect A 7\n", "")
        self.assertEqual(
            replay(omitted.splitlines()), "line 9: A/12 got accept, expected busy"
        )

    def test_exempt_stream_counts(self):
        lines = [
            "policy A 1 2",
            "request A 7 11 1 present",
            "accept A 11",
            "request A 8 12 2 present",
        ]
        self.assertEqual(replay(lines + ["busy A 12"]), "pass")
        self.assertEqual(
            replay(lines + ["accept A 12"]), "line 5: A/12 got accept, expected busy"
        )
        self.assertEqual(replay(lines), "missing: reply for A/12")
        self.assertEqual(replay(lines + ["gap"]), "missing: line 5")

    def test_policy_change_preserves_open_streams(self):
        lines = [
            "policy A 2 1",
            "request A 7 10 2 present",
            "accept A 10",
            "policy A 1 1",
            "request A 7 11 2 absent",
            "missing A 11",
            "request A 7 11 2 present",
            "busy A 11",
            "policy B 1 1",
            "request B 7 10 2 present",
            "accept B 10",
            "disconnect B 7",
            "request A 7 10 2 present",
            "duplicate A 10",
            "close A 10",
        ]
        self.assertEqual(replay(lines), "pass")
        with self.assertRaisesRegex(ValueError, "wrong reply"):
            replay(lines[:-2] + ["duplicate B 10"])


if __name__ == "__main__":
    unittest.main()
