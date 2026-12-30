"""Can sealing the segment on disk C lose a committed record?

Try all orders of one append to three disks, one restart on C and
one extra delivery of C's first ACK. Preserve lost packets by checking
every prefix. Give only C's report to the metadata service.
"""

import argparse
import subprocess
from collections.abc import Iterable
from pathlib import Path

from search import ROOT, compare, run

SCHEDULER = ROOT / ".lake/build/smoke-cmake/segment_schedule"
HEADER = "segment1 17 2 9 24 writer=1 copies=1,2,3 disks=41/41/41 sent=41,42 heard=1,1,1"


def schedule(
    action: str, requests: Iterable[str] = ()
) -> tuple[list[str], str]:
    if not SCHEDULER.is_file():
        raise FileNotFoundError(
            "Build segment_schedule in .lake/build/smoke-cmake first"
        )

    result = subprocess.run(
        [SCHEDULER, action],
        input="\n".join(requests),
        capture_output=True,
        text=True,
        check=False,
    )
    if result.returncode:
        raise ValueError(result.stderr.strip())
    return result.stdout.splitlines(), result.stderr.strip()


def observations(requests: list[str]) -> list[str]:
    answers = run("Segment.lean", requests)
    return [
        f"{key} | {value}" for key, value in zip(requests, answers, strict=True)
    ]


def check(row: str) -> str:
    """Rebuild each disk and compare the committed count with the seal."""
    key, fields = row.split(" | ")
    rule, *path = key.split()
    disks = ["41"] * 3
    heard = [1] * 3
    queued = fenced = False
    report = "0"
    entry = "active"

    for event in path:
        if event in {"A", "B"}:
            disks["AB".index(event)] = "41,42"
        elif event == "C":
            queued = not fenced
        elif event == "flush":
            if queued:
                disks[2] = "41,42"
            queued = False
        elif event == "crash":
            queued = False
        elif event in {"a", "b", "c"}:
            sender = "abc".index(event)
            heard[sender] = len(disks[sender].split(","))
        elif event == "old":
            continue
        elif event == "stop":
            entry = "closing"
        elif event == "report":
            if rule != "early":
                if queued:
                    disks[2] = "41,42"
                fenced, queued = True, False
            report = disks[2]
        elif event == "seal":
            entry = f"sealed:{report}"
        elif event == "roll":
            entry = f"rolled:{report}:{24 + len(report.split(','))}"
        else:
            raise ValueError(f"bad delivery {event}")

    promised = min(heard[:2] if rule == "two" else heard)
    expected = [
        *disks,
        42 if queued else 0,
        int(fenced),
        *heard,
        promised,
        report,
        entry,
    ]
    if fields.split() != list(map(str, expected)):
        raise ValueError(f"{row}: expected {expected}")

    if "seal" in path and promised > len(report.split(",")):
        return "commit past seal"
    return "ok"


def search(rule: str) -> list[str]:
    requests, counts = schedule(rule)
    rows = observations(requests)
    failures = [row for row in rows if check(row) != "ok"]
    if rule == "all" and failures:
        raise ValueError(failures[0])
    if rule != "all" and not failures:
        raise ValueError(f"missed unsafe rule: {rule}")

    print(counts)
    if failures:
        print(f"commit past seal: {failures[0].split(' | ')[0]}")
    return rows


def replay(lines: list[str]) -> list[str]:
    if len(lines) < 2 or lines[0] != HEADER:
        raise ValueError("wrong initial disks")

    requests = [line.split(" | ")[0] for line in lines[1:]]
    schedule("--check", requests)
    actual = observations(requests)
    compare(lines, [HEADER, *actual])
    failures = [row for row in actual if check(row) != "ok"]
    for row in failures:
        if row.startswith("all "):
            raise ValueError(f"commit past seal: {row}")
    return failures


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    action = parser.add_mutually_exclusive_group()
    action.add_argument("--record", type=Path)
    action.add_argument("--replay", type=Path)
    args = parser.parse_args()
    if args.replay:
        lines = args.replay.read_text(encoding="ascii").splitlines()
        failures = replay(lines)
        print(
            f"{len(lines) - 1} observations, {len(failures)} commits past seal"
        )
        return

    lines = [HEADER]
    for rule in ("all", "two", "early"):
        lines.extend(search(rule))
    if args.record:
        args.record.write_text("\n".join(lines) + "\n", encoding="ascii")


if __name__ == "__main__":
    main()
