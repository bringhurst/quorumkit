"""Compare the model with the bytes each office saved in the C++ run."""

import subprocess

from search import ROOT


def decode(line: str, reader: int) -> str:
    # Decode the recording here so a misplaced separator or a wrong
    # reader ID cannot disappear in a comparison of the two verdicts.
    header, records = line.split("|")
    assert header.split() == ["7", str(reader), "0"]
    return " ".join(bytes.fromhex(r).decode("ascii") for r in records.split())


def test_election() -> None:
    report = subprocess.check_output(
        [
            "lake",
            "env",
            "lean",
            "-DwarningAsError=true",
            "--run",
            "lean/examples/segmented-log/Election.lean",
        ],
        cwd=ROOT,
        text=True,
    )

    expected = []
    for mode in ("all", "in-sync", "stale", "repair"):
        recording = subprocess.check_output(
            [ROOT / ".lake/build/smoke-cmake/election", mode], text=True
        )
        first, second = recording.splitlines()
        expected.append(f"{mode}: {decode(first, 10)} | {decode(second, 20)}")

    assert report.splitlines() == expected
