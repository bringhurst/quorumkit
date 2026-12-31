"""Does the guide show the same replies and counts as the program?"""

import re
import shutil
import subprocess
import sys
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

    def test_saved_results(self, tmp_path: Path) -> None:
        # Bob has only the reader and the recording. Ignore modules in
        # the source tree and the user's Python search path.
        for name in ("history.py", "retry.case"):
            shutil.copyfile(Path(__file__).with_name(name), tmp_path / name)

        self.check_output(
            "receipts.md",
            [sys.executable, "-I", "-S", "history.py", "retry.case"],
            tmp_path,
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
