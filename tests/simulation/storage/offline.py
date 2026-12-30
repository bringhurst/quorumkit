"""Run a numbered recording from a directory with no live voters."""

import subprocess
from pathlib import Path

from search import ROOT

CHECKER = ROOT / ".lake/build/smoke-cmake/tools/quorumkit-check-history"


def replay(path: Path, lines: list[str], status: int, expected: str) -> None:
    path.write_text("\n".join(lines) + "\n", encoding="ascii")
    with path.open("rb") as source:
        run = subprocess.run(
            [CHECKER],
            stdin=source,
            capture_output=True,
            text=True,
            cwd=path.parent,
        )

    assert run.returncode == status, run
    assert run.stdout == expected + "\n"
    assert run.stderr == ""


def check_gaps(path: Path, recording: list[str]) -> None:
    # Keep the original numbers, including the final end marker.
    for index in range(len(recording)):
        cut = recording[:index] + recording[index + 1 :]
        replay(path, cut, 2, f"incomplete: missing event {index + 1}")
