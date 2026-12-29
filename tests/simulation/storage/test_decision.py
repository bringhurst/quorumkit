"""What durable evidence did the leader have before each message?"""

import itertools
import subprocess
from collections import defaultdict
from dataclasses import dataclass
from functools import partial

import pytest
from search import ROOT, compare

PROGRAM = "lean/examples/atomic-commit/Decision.lean"


def compare_event(context: str, found: object, want: object) -> None:
    if found != want:
        raise ValueError(f"{context}: expected {want}, got {found}")


@dataclass
class Acceptor:
    promise: str | None = None
    accepted: tuple[str, str] | None = None


@dataclass(frozen=True)
class Recovery:
    east: tuple[str, str] | None
    decision: str


def observe(lines: list[str]) -> Recovery:
    kind, west, schedule = lines[0].split()
    votes = {"7": west, "8": "yes"}
    expected = "commit" if west == "yes" else "abort"
    slots = votes if kind == "each" else {"0": expected}
    prepared = {}
    learned: dict[str, str] = {}
    disks: dict[tuple[str, str], Acceptor] = defaultdict(Acceptor)
    inbox: dict[tuple[str, ...], set[str]] = defaultdict(set)
    pending: tuple[str, ...] | None = None
    decision = None
    east = None
    ballot = "1"

    for index, line in enumerate(lines[1:], 2):
        check = partial(compare_event, f"{lines[0]}, line {index} {line}")
        match line.split():
            case ["save", "vote", group, value]:
                check(value, votes[group])
                prepared[group] = value
            case ["send", "vote", group, value]:
                check(prepared.get(group), value)
            case ["save", "decision", value]:
                check(kind, "two")
                check(prepared, votes)
                check(value, expected)
                decision = value
            case ["save", "promise", slot, peer]:
                check(ballot, "2")
                disks[slot, peer].promise = ballot
            case ["send", "promise", slot, peer, prior]:
                disk = disks[slot, peer]
                check(disk.promise, ballot)
                check(disk.accepted[1] if disk.accepted else "empty", prior)
                inbox["promise", slot, prior].add(peer)
            case ["send", "accept", slot, peer, number, value]:
                check(number, ballot)
                check(value, slots[slot])
                if number == "2":
                    check(inbox["promise", slot, value], {"2"})
                    check(inbox["promise", slot, "empty"], {"3"})
                elif kind == "each":
                    check(prepared.get(slot), value)
                else:
                    check(prepared, votes)
                pending = slot, peer, number, value
            case ["save", "accepted", slot, peer, number, value]:
                check((slot, peer, number, value), pending)
                disks[slot, peer].accepted = number, value
                pending = None
            case ["send", "accepted", slot, peer, number, value]:
                check(disks[slot, peer].accepted, (number, value))
                inbox[number, slot, value].add(peer)
            case ["send", "tell", group, value]:
                check(value, expected)
                if kind == "two":
                    check(decision, value)
                else:
                    for slot, answer in slots.items():
                        witnesses = inbox[ballot, slot, answer]
                        check(
                            witnesses,
                            {"1", "2"} if ballot == "1" else {"2", "3"},
                        )
                pending = group, value
            case ["save", "learned", group, value]:
                check((group, value), pending)
                check(learned.get(group, value), value)
                learned[group] = value
                pending = None
            case ["crash"]:
                check(learned, {"7": expected})
                inbox.clear()
                pending = None
                ballot = "2"
            case ["east", vote, state]:
                check(ballot, "2")
                east = prepared["8"], learned.get("8", "waiting")
                check((vote, state), east)
            case ["restart", host]:
                check(host, "coordinator" if kind == "two" else "leader")
            case ["send", "prepare" | "prepare2" | "query", *_]:
                continue
            case _:
                raise ValueError(line)

    compare_event(lines[0], learned, {"7": expected, "8": expected})
    compare_event(lines[0], east is not None, schedule == "crash")
    return Recovery(east, learned["8"])


def test_recovery() -> None:
    command = [
        "lake",
        "env",
        "lean",
        "-DwarningAsError=true",
        "--run",
        PROGRAM,
        "--trace",
    ]
    log = subprocess.check_output(command, cwd=ROOT, text=True)
    replay = subprocess.check_output(command, cwd=ROOT, text=True)
    compare(log.splitlines(), replay.splitlines())

    cuts: dict[str, dict[str, Recovery]] = defaultdict(dict)
    runs = ("\n" + log).split("\nstart ")[1:]
    titles = itertools.product(
        ("live", "crash"), ("yes", "no"), ("two", "one", "each")
    )
    for run, (cut, vote, kind) in zip(runs, titles, strict=True):
        lines = run.splitlines()
        assert lines[0] == f"{kind} {vote} {cut}"
        result = observe(lines)
        if result.east is not None:
            cuts[kind][vote] = result

        for index, row in enumerate(lines):
            if row.startswith("save accepted "):
                with pytest.raises(ValueError, match="send accepted"):
                    observe(lines[:index] + lines[index + 1 :])

    # East sees the same local state under two different outcomes.
    # Recovery needs another participant's durable evidence.
    for pair in cuts.values():
        assert pair["yes"].east == pair["no"].east
        assert pair["yes"].decision == "commit"
        assert pair["no"].decision == "abort"
