"""Can four working desks report four deaths?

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

from reference import Network

HERE = Path(__file__).resolve().parent
HOST = HERE.parents[2] / ".lake/build/smoke-cmake/swim_schedule"
TRIALS = {
    "": ("crash", "quiet", "relay", "silent", "well", "cut", "pause"),
    "pace": ("crash+pace", "well+pace", "cut+pace", "pause+pace"),
    "confirm": (
        "crash+confirm",
        "relay+confirm",
        "well+confirm",
        "cut+confirm",
        "pause+confirm",
    ),
    "buddy": (
        "crash+buddy",
        "well+buddy",
        "cut+buddy",
        "pause+buddy",
        "crowded",
        "crowded+buddy",
    ),
}


def expected_headers(page: str) -> list[str]:
    """Check coverage even when the native host skips a whole schedule."""
    cases = []
    for trial in TRIALS[page]:
        name = trial.partition("+")[0]

        # Skip C's offset when it has stopped. In relay and silent
        # runs B and D each have just two candidates.
        sizes = (3, 3, 3, 3)
        if name in ("crash", "quiet"):
            sizes = (3, 3, 1, 3)
        if name in ("relay", "silent"):
            sizes = (3, 2, 1, 2)

        for offsets in product(*map(range, sizes)):
            positions = " ".join(map(str, offsets))
            cases.append(f"swim2 {trial} {positions}")
    return cases


def measure(
    name: str, lines: list[str], policy: str = ""
) -> dict[str, int | None]:
    misses = []
    suspicions = []
    deaths = []
    probes = 0
    nacks = 0
    forwarded = 0
    expired = 0
    copies = 0
    changed = 0
    target = None
    refuted = None
    views: dict[tuple[str, str], str] = {}

    for line in lines:
        time, observer, action, *args = line.split()

        if action == "probe":
            probes += 1
        if action in ("send", "drop"):
            nacks += int(args[2] == "nack")
            copies += sum(arg.endswith(":suspect") for arg in args)

        if action == "result":
            if args[-1] == "miss":
                misses.append(int(time))

                # On wake A first runs the expired timer for its probe
                # at time zero. Follow that peer through its refutation.
                if observer == "0" and args[2] == "0":
                    target = args[1]
            if args[-1].startswith("via:"):
                forwarded += 1

        if action == "alarm":
            expired += 1

        if action in ("see", "refute"):
            subject, _, state = args[0].split(":")
            changed = int(time)
            views[observer, subject] = args[0]

            if action == "refute" and observer == target and refuted is None:
                refuted = changed

            if state == "suspect":
                suspicions.append(changed)
            if state == "dead":
                deaths.append(changed)

    if name in ("well", "cut", "pause", "crowded"):
        counts: dict[str, int | None] = {
            "relayed replies": forwarded,
            "misses": len(misses),
            "false suspicions": len(suspicions),
            "false deaths": len(deaths),
        }
        if name in ("pause", "crowded"):
            counts["probes"] = probes
            counts["NACKs sent"] = nacks
            counts["suspicions sent"] = copies
            counts["local expirations"] = expired
            counts["A's target refutes after wake (ms)"] = (
                refuted - 36 if refuted is not None else None
            )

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

    grace = deaths[0] - misses[0]
    longest = 40 if policy == "confirm" else 20
    if suspicions[0] != misses[0] or not 20 <= grace <= longest:
        raise ValueError("Unexpected wait after the first miss")

    counts = {
        "first miss (ms)": misses[0],
        "first to last suspicion (ms)": (
            suspicions[-1] - suspicions[0] if len(suspicions) == 3 else None
        ),
        "local expirations": expired,
        "all see C dead (ms)": deaths[-1] if len(deaths) == 3 else None,
    }
    if name == "crash":
        counts["probes"] = probes
        counts["NACKs sent"] = nacks

    if name in ("crash", "relay"):
        counts["suspicions sent"] = copies
        counts["first miss to first death (ms)"] = grace

    return counts


def compare(case: str, index: int, expected: str, actual: str) -> None:
    if expected != actual:
        raise ValueError(
            f"{case}, event {index}: expected {expected!r}, got {actual!r}"
        )


Stats = dict[str, dict[str, Counter[int | None]]]
DEATHS = ("false deaths", "change in false deaths")
PAIRS = {
    "crash": ("all see C dead (ms)", "extra time until all see C dead (ms)"),
    "pause": DEATHS,
    "crowded": DEATHS,
}


def check(
    cases: list[str], trace: str, model: str, saved: str | None = None
) -> Stats:
    lines = StringIO(trace)
    witnesses = {"Lean": StringIO(model)}
    if saved is not None:
        witnesses["replay"] = StringIO(saved)

    stats: Stats = {}
    baseline: dict[tuple[str, ...], int | None] = {}

    for case in cases:
        _, trial, *offsets = case.split()
        name, _, policy = trial.partition("+")
        prediction = Network(name, list(map(int, offsets)), policy).run()
        events = []

        for index, expected in enumerate([case, *prediction]):
            actual = next(lines, "<end>")
            compare(case, index, expected + "\n", actual)
            for source, witness in witnesses.items():
                compare(
                    f"{source} {case}", index, actual, next(witness, "<end>")
                )

            if index:
                events.append(actual)

        counts = measure(name, events, policy)
        if name in PAIRS:
            # Pair runs by the fault and all four sample offsets.
            key = (name, *offsets)
            metric, change = PAIRS[name]
            value = counts[metric]

            if not policy:
                baseline[key] = value
            else:
                old = baseline[key]
                counts[change] = (
                    value - old
                    if value is not None and old is not None
                    else None
                )

        metrics = stats.setdefault(trial, defaultdict(Counter))
        for label, value in counts.items():
            metrics[label][value] += 1

    for source, stream in {"native": lines, **witnesses}.items():
        if next(stream, None) is not None:
            raise ValueError(f"{source}: extra events after the last schedule")

    return stats


def summary(stats: Stats, page: str) -> str:
    result = []
    for name in TRIALS[page]:
        result.append(name)
        for key, counts in stats[name].items():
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

    # C++ chooses the samples, wakes each desk and delivers the packets.
    # Feed only the starting conditions to Lean and the Python predictor.
    trace = subprocess.check_output([HOST], encoding="ascii", timeout=90)
    if args.record:
        args.record.write_text(trace, encoding="ascii")

    cases = [s for s in trace.splitlines() if s.startswith("swim2 ")]
    if cases != [case for page in TRIALS for case in expected_headers(page)]:
        raise ValueError("Expected the full set of swim2 schedules")

    command = ["lake", "env", "lean", "-DwarningAsError=true", "--run"]
    run = subprocess.run(
        [*command, HERE / "Delays.lean"],
        input="\n".join(cases) + "\n",
        stdout=subprocess.PIPE,
        text=True,
        check=False,
        timeout=90,
    )
    if run.returncode:
        raise SystemExit(run.stdout[-1000:])

    saved = args.replay.read_bytes().decode("ascii") if args.replay else None
    stats = check(cases, trace, run.stdout, saved)
    for page in TRIALS:
        text = summary(stats, page)
        print(text, end="")

        guide = HERE.parents[2] / f"website/docs/swim/{page or 'delays'}.md"
        if f"```text\n{text}```" not in guide.read_text():
            raise ValueError(f"Update the measurements in {guide}")


if __name__ == "__main__":
    main()
