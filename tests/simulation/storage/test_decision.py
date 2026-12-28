"""What durable evidence did the leader have before each message?"""

import itertools
import subprocess
import unittest
from collections import defaultdict

from search import ROOT, compare

PROGRAM = "lean/examples/atomic-commit/Decision.lean"


def observe(lines):
    kind, west, schedule = lines[0].split()
    votes = {"7": west, "8": "yes"}
    expected = "commit" if west == "yes" else "abort"
    slots = votes if kind == "each" else {"0": expected}
    prepared = {}
    learned = {}
    disk = {}
    promises = {}
    inbox = defaultdict(set)
    pending = None
    decision = None
    east = None
    ballot = "1"

    def check(found, want):
        if found != want:
            raise ValueError(
                f"{lines[0]}, line {index} {line}: expected {want}, got {found}"
            )

    for index, line in enumerate(lines[1:], 2):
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
                promises[slot, peer] = ballot
            case ["send", "promise", slot, peer, prior]:
                check(promises.get((slot, peer)), ballot)
                check(disk.get((slot, peer), (None, "empty"))[1], prior)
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
                disk[slot, peer] = number, value
                pending = None
            case ["send", "accepted", slot, peer, number, value]:
                check(disk.get((slot, peer)), (number, value))
                inbox[number, slot, value].add(peer)
            case ["send", "tell", group, value]:
                check(value, expected)
                if kind == "two":
                    check(decision, value)
                else:
                    for slot, answer in slots.items():
                        witnesses = inbox[ballot, slot, answer]
                        check(witnesses, {"1", "2"} if ballot == "1" else {"2", "3"})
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

    check(learned, {"7": expected, "8": expected})
    check(east is not None, schedule == "crash")
    return east, learned["8"]


class DecisionTest(unittest.TestCase):
    def test_recovery(self):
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

        cuts = defaultdict(dict)
        runs = ("\n" + log).split("\nstart ")[1:]
        titles = itertools.product(
            ("live", "crash"), ("yes", "no"), ("two", "one", "each")
        )
        for run, (cut, vote, kind) in zip(runs, titles, strict=True):
            lines = run.splitlines()
            self.assertEqual(lines[0], f"{kind} {vote} {cut}")
            local, final = observe(lines)
            if local:
                cuts[kind][vote] = local, final

            for index, row in enumerate(lines):
                if row.startswith("save accepted "):
                    with self.assertRaisesRegex(ValueError, "send accepted"):
                        observe(lines[:index] + lines[index + 1 :])

        for pair in cuts.values():
            self.assertEqual(pair["yes"][0], pair["no"][0])
            for guess in ("commit", "abort"):
                self.assertEqual(sum(answer != guess for _, answer in pair.values()), 1)


if __name__ == "__main__":
    unittest.main()
