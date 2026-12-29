"""Can a receipt outlive the last record on disk C?

Try all orders of one append to three disks, one restart on C and
one extra delivery of C's first ACK. Preserve lost packets by checking
every prefix. Give only C's report to the metadata service.
"""

import argparse
from collections.abc import Iterable, Iterator
from dataclasses import dataclass
from pathlib import Path

from search import compare, explore, run

HEADER = "segment1 17 2 9 24 writer=1 copies=1,2,3 disks=41/41/41 sent=41,42 heard=1,1,1"


@dataclass(frozen=True)
class Schedule:
    done: frozenset[str] = frozenset()
    queued: bool = False
    durable: bool = False
    # A late flush can change C's disk after a premature report.
    reported: bool = False


def choices(state: Schedule, early: bool) -> Iterator[tuple[str, Schedule]]:
    done = state.done

    def take(
        event: str,
        *,
        queued: bool = state.queued,
        durable: bool = state.durable,
        reported: bool = state.reported,
    ) -> tuple[str, Schedule]:
        return event, Schedule(done | {event}, queued, durable, reported)

    for disk in "AB":
        if disk not in done:
            yield take(disk)
        elif disk.lower() not in done:
            yield take(disk.lower())

    if "C" not in done:
        yield take("C", queued=early or "report" not in done)
    if state.queued:
        yield take("flush", queued=False, durable=True)
    if state.durable and "c" not in done:
        yield take("c")
    if "old" not in done:
        yield take("old")
    if "crash" not in done:
        yield take("crash", queued=False)

    if "stop" not in done:
        yield take("stop")
    elif "report" not in done:
        saved = state.durable or (state.queued and not early)
        yield take(
            "report",
            queued=state.queued and early,
            durable=saved,
            reported=saved,
        )
    elif "seal" not in done:
        yield take("seal")
    elif "roll" not in done:
        yield take("roll")


def observations(rule: str, paths: Iterable[tuple[str, ...]]) -> list[str]:
    requests = [" ".join((rule, *path)) for path in paths]
    answers = run("Segment.lean", requests)
    return [
        f"{key} | {value}" for key, value in zip(requests, answers, strict=True)
    ]


def check(row: str) -> str:
    """Rebuild each disk from deliveries. Compare the receipt with the seal."""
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
        return "receipt past seal"
    return "ok"


def search(rule: str) -> list[str]:
    graph = explore(Schedule(), lambda state: choices(state, rule == "early"))
    rows = observations(rule, graph.paths)
    failures = [row for row in rows if check(row) != "ok"]
    if rule == "all" and failures:
        raise ValueError(failures[0])
    if rule != "all" and not failures:
        raise ValueError(f"missed unsafe rule: {rule}")

    print(f"{rule}: {graph.summary()}")
    if failures:
        print(f"receipt past seal: {failures[0].split(' | ')[0]}")
    return rows


def replay(lines: list[str]) -> list[str]:
    if len(lines) < 2 or lines[0] != HEADER:
        raise ValueError("wrong initial disks")

    requests = [line.split(" | ")[0] for line in lines[1:]]
    for request in requests:
        rule, *path = request.split()
        state = Schedule()
        for event in path:
            allowed = dict(choices(state, rule == "early"))
            if event not in allowed:
                raise ValueError(f"unexpected {event}: {request}")
            state = allowed[event]

    answers = run("Segment.lean", requests)
    actual = [
        f"{request} | {answer}"
        for request, answer in zip(requests, answers, strict=True)
    ]
    compare(lines, [HEADER, *actual])
    failures = [row for row in actual if check(row) != "ok"]
    for row in failures:
        if row.startswith("all "):
            raise ValueError(f"receipt past seal: {row}")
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
            f"{len(lines) - 1} observations, {len(failures)} receipts past seal"
        )
        return

    lines = [HEADER]
    for rule in ("all", "two", "early"):
        lines.extend(search(rule))
    if args.record:
        args.record.write_text("\n".join(lines) + "\n", encoding="ascii")


if __name__ == "__main__":
    main()
