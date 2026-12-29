"""Race adjacent edits, then count writers on every key after each save."""

from collections.abc import Iterator, Sequence
from dataclasses import dataclass, replace

import pytest
from search import ROOT, explore, run

MODEL = ROOT / "lean/examples/sharding/Transfer.lean"
SAVES = (
    ("freeze", "seal", "copy")
    + ("prepare",) * 5
    + ("decide", "publish", "activate")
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


def choices(state: Race) -> Iterator[tuple[str, Race]]:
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


@dataclass(frozen=True)
class Grant:
    group: int
    generation: int
    serving: bool


@dataclass(frozen=True)
class View:
    version: int
    operation: int
    intents: int
    prepares: int
    decided: bool
    grants: list[Grant]


def owners(events: Sequence[str]) -> Iterator[Grant]:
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
            # Neither edit moves a key in [8, 12).
            yield Grant(10, 1, True)
            continue

        group, generation = (
            (target, 2) if changed and published else (original, 1)
        )
        yield Grant(group, generation, not (paused and changed))


def observe(line: str) -> View:
    version, operation, intents, prepares, decided, *rows = line.split()
    if decided not in ("true", "false"):
        raise ValueError(f"bad decision {decided}")

    mapped = {}
    for row in rows:
        start, end, group, generation = map(int, row[:-1].split(":"))
        if row[-1] not in "+-" or not (0 <= start < 16 and 0 <= end < 16):
            raise ValueError(f"bad row {row}")

        for offset in range((end - start) % 16 or 16):
            key = (start + offset) % 16
            if key in mapped:
                raise ValueError(f"overlap at key {key}")

            mapped[key] = Grant(group, generation, row[-1] == "+")

    return View(
        int(version),
        int(operation),
        int(intents),
        int(prepares),
        decided == "true",
        [mapped[key] for key in range(16)],
    )


def test_each_save() -> None:
    search = explore(Race(), choices)
    print(f"neighbors: {search.summary()}")
    requests = [" ".join(("current", *events)) for events in search.paths]
    answers = run(MODEL, requests, "--replay")
    for events, line in zip(search.paths, answers, strict=True):
        operation = next((IDS[event] for event in events if event in IDS), 0)
        expected = View(
            version=int("publish" in events),
            operation=operation,
            intents=int(bool(operation)),
            prepares=events.count("prepare"),
            decided="decide" in events,
            grants=list(owners(events)),
        )
        assert observe(line) == expected, events


def test_serving_on_intent() -> None:
    initial, both = run(MODEL, ["early", "early split"], "--replay")
    assert observe(initial).grants == list(owners(()))
    with pytest.raises(ValueError, match="overlap at key 12"):
        observe(both)


def test_missing_prepare() -> None:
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
    assert observe(answer) == View(
        0, 41, 1, 4, False, list(owners(events[:-2]))
    )
