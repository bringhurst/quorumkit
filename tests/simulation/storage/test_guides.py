"""Does the guide print the same receipt and counts as the program?"""

import re
import subprocess
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
GUIDES = ROOT / "website/docs/storage"


class GuideTest(unittest.TestCase):
    def check_output(self, page, command, directory=ROOT):
        text = (GUIDES / page).read_text(encoding="utf-8")
        flags = re.MULTILINE | re.DOTALL
        blocks = re.findall(r"^```text\n(.*?)^```$", text, flags)
        self.assertTrue(blocks, page)

        output = subprocess.check_output(command, cwd=directory, text=True)
        self.assertEqual(output, blocks[-1], page)

    def test_receipts(self):
        self.check_output(
            "receipts.md",
            ["python3", "-B", "history.py", "retry.case"],
            Path(__file__).resolve().parent,
        )

    def test_shop(self):
        native = ROOT / "tests/simulation/storage/shop/native"
        self.check_output(
            "shop.md",
            [
                "python3",
                "-B",
                "tests/simulation/storage/replay.py",
                native / "customer.case",
                native / "operator.case",
            ],
        )

    def test_lean(self):
        for page, example in [
            ("ring.md", "sharding/Orders"),
            ("routes.md", "sharding/Routes"),
            ("transfer.md", "sharding/Transfer"),
            ("seal.md", "segmented-log/Seal"),
            ("stream.md", "segmented-log/Stream"),
            ("decision.md", "atomic-commit/Decision"),
            ("stores.md", "placement/Stores"),
            ("exchange.md", "swim/Exchange"),
        ]:
            with self.subTest(page=page):
                self.check_output(
                    page,
                    [
                        "lake",
                        "env",
                        "lean",
                        "-DwarningAsError=true",
                        "--run",
                        f"lean/examples/{example}.lean",
                    ],
                )


if __name__ == "__main__":
    unittest.main()
