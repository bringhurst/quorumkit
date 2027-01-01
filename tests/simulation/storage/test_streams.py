"""Can the same peak hide a bad admission?"""

import subprocess
from bisect import bisect_right
from itertools import accumulate
from pathlib import Path

import pytest
from streams import replay

ROOT = Path(__file__).resolve().parents[3]


def run_stream(option: str) -> str:
    return subprocess.check_output(
        [
            "lake",
            "env",
            "lean",
            "-DwarningAsError=true",
            "--run",
            "lean/examples/segmented-log/Stream.lean",
            option,
        ],
        text=True,
        cwd=ROOT,
    )


def test_flush_credit() -> None:
    lines = iter(run_stream("--flush").splitlines())
    for shape, sizes in [("equal", [3] * 24), ("mixed", [0, 5, 4] * 8)]:
        ends = list(accumulate(sizes, initial=0))
        for sender in ["fixed", "adaptive"]:
            flushed = tick = 0
            width, records, limit = 2, 2, 6
            while flushed < len(sizes):
                tick += 1
                # Locate the last complete frame that fits both grants.
                # An empty frame can end at the preceding byte offset.
                received = min(records, bisect_right(ends, limit) - 1)
                row = next(lines).split()
                assert row[:2] == [shape, sender]
                assert list(map(int, row[2:])) == [
                    tick,
                    records,
                    limit,
                    received,
                    flushed,
                    received - flushed,
                    sum(sizes[flushed:received]),
                ]

                if tick % 4 == 3:
                    continue
                flushed = received
                if sender == "adaptive":
                    width = (
                        max(1, width // 2)
                        if tick % 4 == 0
                        else min(6, width + 1)
                    )

                records = max(records, flushed + width)
                limit = max(limit, ends[flushed] + max(5, 3 * width))

    assert list(lines) == []


def test_disconnect() -> None:
    trace = run_stream("--policy")
    assert replay(trace.splitlines()) == "pass"

    # The peak stays at two. Version 2 has to wait for a slot.
    changed = trace.replace("7 11 1 present", "7 11 2 present")
    assert (
        replay(changed.splitlines()) == "line 5: A/11 got accept, expected busy"
    )

    omitted = trace.replace("disconnect A 7\n", "")
    assert (
        replay(omitted.splitlines()) == "line 9: A/12 got accept, expected busy"
    )


def test_exempt_stream_counts() -> None:
    lines = [
        "policy A 1 2",
        "request A 7 11 1 present",
        "accept A 11",
        "request A 8 12 2 present",
    ]
    assert replay(lines + ["busy A 12"]) == "pass"
    assert (
        replay(lines + ["accept A 12"])
        == "line 5: A/12 got accept, expected busy"
    )
    assert replay(lines) == "missing: reply for A/12"
    assert replay(lines + ["gap"]) == "missing: line 5"


def test_policy_change_preserves_open_streams() -> None:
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
    assert replay(lines) == "pass"
    with pytest.raises(ValueError, match="wrong reply"):
        replay(lines[:-2] + ["duplicate B 10"])
