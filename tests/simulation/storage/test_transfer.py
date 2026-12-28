"""Race adjacent edits, then count writers on every key after each save."""

import unittest
from dataclasses import dataclass, replace

from search import ROOT, explore, run

MODEL = ROOT / "lean/examples/sharding/Transfer.lean"
SAVES = (
    ("freeze", "seal", "copy") + ("prepare",) * 5 + ("decide", "publish", "activate")
)
IDS = {"split": 41, "merge": 42}


@dataclass(frozen=True)
class Race:
    winner: str = ""
    progress: int = 0
    restart: bool = False
    contended: bool = False
    aborted: bool = False
    repeated: bool = False


def choices(state):
    if not state.restart:
        yield "restart", replace(state, restart=True)

    if not state.winner:
        for request in IDS:
            yield request, replace(state, winner=request)
        return

    if not state.contended:
        other = "merge" if state.winner == "split" else "split"
        yield other, replace(state, contended=True)

    if not state.aborted and state.progress > 0:
        yield "abort", replace(state, aborted=True)

    if state.progress < len(SAVES):
        yield SAVES[state.progress], replace(state, progress=state.progress + 1)
    elif not state.repeated:
        yield "activate", replace(state, repeated=True)


def owners(events):
    winner = next((event for event in events if event in IDS), "")
    published = "publish" in events
    paused = "freeze" in events and "activate" not in events

    for key in range(16):
        if key >= 12 or key < 4:
            changed = winner == "split"
            target = 11 if key >= 12 else 12
            original = 7
        elif key < 8:
            changed = winner == "merge"
            target = 13
            original = 8 if key < 6 else 9
        else:
            changed = False
            original = 10

        group, generation = (target, 2) if changed and published else (original, 1)
        yield group, generation, not (paused and changed)


def observe(line):
    version, operation, jobs, prepares, decided, *rows = line.split()
    mapped = {}
    for row in rows:
        start, end, group, generation = map(int, row[:-1].split(":"))
        if row[-1] not in "+-" or not (0 <= start < 16 and 0 <= end < 16):
            raise ValueError(f"bad row {row}")

        for offset in range((end - start) % 16 or 16):
            key = (start + offset) % 16
            if key in mapped:
                raise ValueError(f"overlap at key {key}")
            mapped[key] = group, generation, row[-1] == "+"

    return (
        int(version),
        int(operation),
        int(jobs),
        int(prepares),
        decided,
        [mapped[key] for key in range(16)],
    )


class TransferTest(unittest.TestCase):
    def test_each_save(self):
        search = explore(Race(), choices)
        print(f"neighbors: {search}")
        requests = [" ".join(("current", *events)) for events in search.paths]
        answers = run(MODEL, requests, "--replay")
        for events, line in zip(search.paths, answers, strict=True):
            operation = next((IDS[event] for event in events if event in IDS), 0)
            expected = (
                int("publish" in events),
                operation,
                int(bool(operation)),
                events.count("prepare"),
                str("decide" in events).lower(),
                list(owners(events)),
            )
            self.assertEqual(observe(line), expected, events)

    def test_serving_on_intent(self):
        initial, both = run(MODEL, ["early", "early split"], "--replay")
        self.assertEqual(observe(initial)[-1], list(owners(())))
        with self.assertRaisesRegex(ValueError, "overlap at key 12"):
            observe(both)

    def test_missing_prepare(self):
        events = [
            "split",
            "freeze",
            "seal",
            "copy",
            *(4 * ["prepare"]),
            "decide",
            "publish",
        ]
        [answer] = run(MODEL, [" ".join(["current", *events])], "--replay")
        self.assertEqual(
            observe(answer), (0, 41, 1, 4, "false", list(owners(events[:-2])))
        )


if __name__ == "__main__":
    unittest.main()
