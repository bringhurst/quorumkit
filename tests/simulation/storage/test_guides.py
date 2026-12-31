"""Does the guide print the same receipt and counts as the program?"""

import re
import subprocess
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[3]
GUIDES = ROOT / "website/docs/storage"


class TestGuide:
    def check_output(
        self, page: str, command: list[str | Path], directory: Path = ROOT
    ) -> None:
        text = (GUIDES / page).read_text(encoding="utf-8")
        flags = re.MULTILINE | re.DOTALL
        blocks = re.findall(r"^```text\n(.*?)^```$", text, flags)
        assert blocks, page

        output = subprocess.check_output(command, cwd=directory, text=True)
        assert output == blocks[-1], page

    def test_receipts(self) -> None:
        self.check_output(
            "receipts.md",
            ["python3", "-B", "history.py", "retry.case"],
            Path(__file__).resolve().parent,
        )

    def test_recordings(self) -> None:
        native = ROOT / "tests/simulation/storage/recordings/native"
        self.check_output(
            "recordings.md",
            [
                "python3",
                "-B",
                "tests/simulation/storage/replay.py",
                native / "caller.case",
                native / "operator.case",
            ],
        )

    @pytest.mark.parametrize(
        ("page", "example"),
        [
            ("ring.md", "sharding/Districts"),
            ("routes.md", "sharding/Routes"),
            ("transfer.md", "sharding/Transfer"),
            ("seal.md", "segmented-log/Seal"),
            ("lost-reply.md", "segmented-log/Archive"),
            ("stream.md", "segmented-log/Stream"),
            ("decision.md", "atomic-commit/Decision"),
            ("stores.md", "placement/Stores"),
            ("exchange.md", "swim/Exchange"),
        ],
    )
    def test_lean(self, page: str, example: str) -> None:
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
