"""Can a healthy shop report four deaths?

Pause A for 35 ms. Each neighbor can mark A dead. On waking A can
make the same mistake about a neighbor. Count every change to dead,
including the ones a later ping puts right.
"""

import argparse
import subprocess
from collections import Counter, defaultdict
from io import StringIO
from itertools import product
from pathlib import Path

from reference import Shop

HERE = Path(__file__).resolve().parent


def schedules() -> list[str]:
    cases = []
    for name in ("crash", "quiet", "relay", "silent", "well", "cut", "pause"):
        # Skip C's offset when it has stopped. In the last two crash
        # experiments B and D each have just two candidates.
        sizes = (3, 3, 3, 3)
        if name in ("crash", "quiet"):
            sizes = (3, 3, 1, 3)
        if name in ("relay", "silent"):
            sizes = (3, 2, 1, 2)

        for offsets in product(*map(range, sizes)):
            positions = " ".join(map(str, offsets))
            cases.append(f"swim1 {name} {positions}")
    return cases


def measure(name: str, lines: list[str]) -> dict[str, int | None]:
    misses = []
    suspicions = []
    deaths = []
    forwarded = 0
    expired = 0
    changed = 0
    views: dict[tuple[str, str], str] = {}

    for line in lines:
        time, observer, action, *args = line.split()
        if action == "result":
            if args[-1] == "miss":
                misses.append(int(time))
            if args[-1].startswith("via:"):
                forwarded += 1

        if action == "alarm":
            expired += 1

        if action in ("see", "refute"):
            subject, _, state = args[0].split(":")
            changed = int(time)
            views[observer, subject] = args[0]
            if state == "suspect":
                suspicions.append(changed)
            if state == "dead":
                deaths.append(changed)

    if name in ("well", "cut", "pause"):
        counts: dict[str, int | None] = {
            "relayed replies": forwarded,
            "misses": len(misses),
            "false suspicions": len(suspicions),
            "false deaths": len(deaths),
        }
        if name == "pause":
            counts["local expirations"] = expired

            # A peer that never heard about a refutation can still be
            # wrong after every timer has fired. Check all twelve rows.
            current = all(
                views.get((i, j), f"{j}:0:alive")
                == views.get((j, j), f"{j}:0:alive")
                for i in "0123"
                for j in "0123"
                if i != j
            )
            counts["current after wake (ms)"] = (
                changed - 36 if current else None
            )
        return counts

    # Only probes of C can fail in the crash runs.
    if not misses or any(j != "2" for _, j in views):
        raise ValueError("Expected a miss and changes about C alone")
    if suspicions[0] != misses[0] or deaths[0] != misses[0] + 20:
        raise ValueError("Expected a full grace period after the first miss")

    return {
        "first miss (ms)": misses[0],
        "first to last suspicion (ms)": (
            suspicions[-1] - suspicions[0] if len(suspicions) == 3 else None
        ),
        "local expirations": expired,
        "all see C dead (ms)": deaths[-1] if len(deaths) == 3 else None,
    }


def compare(case: str, index: int, expected: str, actual: str) -> None:
    if expected != actual:
        raise ValueError(
            f"{case}, event {index}: expected {expected!r}, got {actual!r}"
        )


def check(cases: list[str], trace: str, saved: str | None) -> str:
    lines = StringIO(trace)
    replay = StringIO(saved) if saved is not None else None
    stats: dict[str, dict[str, Counter[int | None]]] = {}

    for case in cases:
        _, name, *offsets = case.split()
        prediction = Shop(name, list(map(int, offsets))).run()
        events = []

        for index, expected in enumerate([case, *prediction]):
            actual = next(lines, "<end>")
            if replay is not None:
                compare(case, index, next(replay, "<end>"), actual)
            compare(case, index, expected + "\n", actual)

            if index:
                events.append(actual)

        metrics = stats.setdefault(name, defaultdict(Counter))
        for key, value in measure(name, events).items():
            metrics[key][value] += 1

    if next(lines, None) is not None or (
        replay is not None and next(replay, None) is not None
    ):
        raise ValueError("Extra events after the last schedule")

    result = []
    for name, metrics in stats.items():
        result.append(name)
        for key, counts in metrics.items():
            values = sorted(n for n in counts if n is not None)
            pairs = [f"{n}:{counts[n]}" for n in values]
            if None in counts:
                pairs.append(f"open:{counts[None]}")
            result.append(f"  {key}  {' '.join(pairs)}")
    return "\n".join(result) + "\n"


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    files = parser.add_mutually_exclusive_group()
    files.add_argument("--record", type=Path)
    files.add_argument("--replay", type=Path)
    args = parser.parse_args()

    cases = schedules()
    saved = None
    if args.replay:
        saved = args.replay.read_bytes().decode("ascii")
        headers = [s for s in saved.splitlines() if s.startswith("swim1 ")]
        if headers != cases:
            # Find the first bad event even if the file ends mid-run.
            check(cases, saved, None)
            raise ValueError("Expected the full set of swim1 schedules")
        cases = headers

    command = ["lake", "env", "lean", "-DwarningAsError=true", "--run"]
    run = subprocess.run(
        [*command, HERE / "Shop.lean"],
        input="\n".join(cases) + "\n",
        stdout=subprocess.PIPE,
        text=True,
        check=False,
        timeout=90,
    )
    if args.record:
        args.record.write_text(run.stdout)
    if run.returncode:
        raise SystemExit(run.stdout[-1000:])

    summary = check(cases, run.stdout, saved)
    print(summary, end="")

    guide = HERE.parents[2] / "website/docs/swim/delays.md"
    if f"```text\n{summary}```" not in guide.read_text():
        raise ValueError(f"Update the measurements in {guide}")


if __name__ == "__main__":
    main()
