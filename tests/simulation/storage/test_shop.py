"""Change one observation at a time and replay the shop without a voter."""

import subprocess
import tempfile
import unittest
from pathlib import Path

from replay import CHECKER, ROOT, recording, replay
from shop import HOSTS, SAVED, compare, metrics


class OfflineTest(unittest.TestCase):
    def test_six_views(self):
        paths = [
            SAVED / host / f"{view}.case"
            for host in HOSTS
            for view in ("customer", "operator")
        ]
        for path, (header, checks) in zip(paths, replay(paths), strict=True):
            self.assertEqual(header, f"shop2 {path.parent.name} {path.stem}")
            compare(path, SAVED / "model" / path.name)
            if path.stem == "operator":
                self.assertEqual(set(checks.values()), {"pass"}, checks)
                self.assertEqual(
                    metrics(path),
                    "reply ticks [10, 2, 10], resume 99 ticks, "
                    "18 disk saves, 31 repair bytes",
                )
                continue

            self.assertEqual(checks.pop("receipts"), "pass")
            self.assertEqual(checks.pop("lists"), "pass")
            for claim, result in checks.items():
                self.assertTrue(result.startswith("missing"), claim)

    def test_changed_fact(self):
        header, *lines = (
            (SAVED / "model/operator.case").read_text(encoding="utf-8").splitlines()
        )
        tape = [line.split(" ", 1)[1] for line in lines]

        # Keep the recorder's sequence contiguous when changing a delivery.
        def move(event, before):
            changed = tape.copy()
            changed.remove(event)
            changed.insert(changed.index(before), event)
            return changed

        def replace(old, new):
            changed = tape.copy()
            changed[changed.index(old)] = new
            return changed

        bo = "reply 42 1 Shirley 7 1"
        duplicate = tape.copy()
        duplicate.insert(duplicate.index(bo), bo)

        initial = "raft a 1 1 put 7 row 12 4 segment 1 0 0 1 1,2,3"
        merged = "raft a 1 3 put 13 activate 52 segment 3 0 0 1 1,2,4"
        split = "raft a 1 2 put 10 intent 51 0 7,8,10,11,12 12:4:7:1 12:0:11:2,0:4:12:2"
        variants = {
            "duplicate": duplicate,
            "delayed": move("reply 41 14 Steve 7 0", "end"),
            "conflict": replace(bo, "reply 42 1 Shirley 7 0"),
            "stale": move(
                "accept 41 14 7 1 90", "stale coordinator route batch refused"
            ),
            "gap": replace("fence 7 1 1 2", "gap fence"),
            "early": move("issue 42 1 Shirley 7 1", "save 3 42 1 Shirley 7 1"),
            "sealed": move("issue 42 1 Shirley 7 1", "raft a 1 6 read 7"),
            "unseen": replace("issue 41 14 Steve 7 0", "gap ack"),
            "missing": replace("ack 7 1 3 2", "gap ack"),
            "lineage": replace(
                "activate 52 1 13 3 1 7:2,12:0", "activate 52 1 13 3 1 7:2,11:0"
            ),
            "roster": replace(split, split.replace("7,8,10", "7,8,9,10")),
            "extent": replace(split, split.replace("0:4:12", "0:3:12")),
            "neighbor": replace(split, split.replace("7,8,10", "7,10")),
            "suffix": replace(
                "read 2 13 43 14 Luna 13 0",
                "read 2 13 43 14 Luna 13 0,42 1 Shirley 13 1",
            ),
            "overlap": replace(split, split.replace("12:0:11", "12:1:11")),
            "children": replace(split, split.replace("11:2,0:4:12", "12:2,0:4:11")),
            "grant": replace("grant 0 7 1 90", "grant 0 8 1 90"),
            "origin": replace(initial, initial.replace("0 0 1", "0 7 1")),
            "writer": replace(initial, initial.replace("0 0 1", "0 0 2")),
            "roster_change": replace(merged, merged.replace("1,2,4", "1,2,3")),
            "duplicate_disk": replace(merged, merged.replace("1,2,4", "1,2,2")),
            "admission": replace("accept 41 14 7 1 90", "accept 41 1 7 1 90"),
            "disk": replace("save 3 42 1 Shirley 7 1", "save 3 42 1 Moon 7 1"),
            "reuse": replace("call 43 14 Luna", "call 41 14 Luna"),
            "double": replace("reserve 4 62 busy", "reserve 4 62 granted"),
            "delete": replace("erase 7 2 3", "erase 7 1 3"),
            "wrong": replace(
                "read 2 7 41 14 Steve 7 0,42 1 Shirley 7 1",
                "read 2 7 41 14 Steve 7 0,42 1 Moon 7 1",
            ),
        }

        with tempfile.TemporaryDirectory() as work:
            paths = []
            for name, variant in variants.items():
                path = Path(work) / name
                events = [f"{tick} {entry}" for tick, entry in enumerate(variant, 1)]
                path.write_text("\n".join([header, *events]) + "\n", encoding="utf-8")
                paths.append(path)

            # An unmarked loss also leaves a hole in the operator's tape.
            dropped = Path(work) / "dropped"
            dropped.write_text(
                "\n".join(
                    [header, *[line for line in lines if not line.startswith("58 ")]]
                ),
                encoding="utf-8",
            )
            paths.append(dropped)
            checks = {
                path.name: result
                for path, (_, result) in zip(paths, replay(paths), strict=True)
            }

        for legal in ("duplicate", "delayed"):
            self.assertEqual(set(checks[legal].values()), {"pass"}, checks[legal])

        self.assertEqual(checks["conflict"]["receipts"], "fail ticks 42,93 order 42")
        self.assertIn("stale", checks["stale"]["ownership"])
        for incomplete in ("gap", "dropped"):
            self.assertEqual(checks[incomplete]["ownership"], "missing link at 58")

        for claim in ("journal", "spares", "copies"):
            self.assertEqual(checks["dropped"][claim], "missing source event at 58")

        self.assertEqual(checks["early"]["issue"], "fail tick 39 disk 3 length 1")
        self.assertEqual(checks["missing"]["issue"], "missing ACK at 42")
        self.assertEqual(checks["unseen"]["issue"], "missing issue at 32")
        self.assertEqual(checks["sealed"]["issue"], "fail tick 61 issue after seal")
        self.assertEqual(checks["suffix"]["receipts"], "fail ticks 160,161 order 42")
        for name in ("early", "missing"):
            self.assertEqual(checks[name]["lists"], "pass")

        self.assertEqual(checks["wrong"]["lists"], "fail ticks 159,160 log 7 offset 1")
        self.assertTrue(checks["wrong"]["receipts"].startswith("fail"))
        self.assertEqual(checks["lineage"]["lineage"], "fail tick 136 key 1")
        self.assertEqual(checks["reuse"]["receipts"], "fail tick 147 order 41 reused")
        self.assertEqual(checks["disk"]["journal"], "fail tick 41 wrong sale on disk 3")
        self.assertEqual(
            checks["roster"]["journal"], "fail tick 74 incomplete prepare roster"
        )
        for change, problem in {
            "extent": "47 changed extent",
            "neighbor": "47 missing participant",
            "overlap": "47 duplicate owner for key 0",
            "children": "78 wrong successor for key 0",
            "grant": "5 wrong grant for key 0",
            "origin": "1 wrong origin for log 7",
            "writer": "21 changed segment 7",
            "roster_change": "146 changed segment 13",
            "duplicate_disk": "134 invalid assignment for log 13",
            "admission": "30 wrong owner for 41",
        }.items():
            self.assertEqual(checks[change]["journal"], f"fail tick {problem}")

        self.assertEqual(
            checks["double"]["spares"], "fail tick 89 expected busy for 62"
        )
        self.assertEqual(checks["delete"]["copies"], "fail tick 101 stale delete")

    def test_unusable_tapes(self):
        for text in ("shop1 model customer\n1 end", "shop2 model operator\n1 pause 2"):
            with tempfile.TemporaryDirectory() as work:
                path = Path(work) / "bad.case"
                path.write_text(text, encoding="utf-8")
                with self.assertRaises(ValueError):
                    recording(path)
                result = subprocess.run(
                    [
                        "lake",
                        "env",
                        "lean",
                        "-DwarningAsError=true",
                        "--run",
                        CHECKER,
                        path,
                    ],
                    cwd=ROOT,
                    capture_output=True,
                    text=True,
                    check=False,
                )
                self.assertNotEqual(result.returncode, 0)


if __name__ == "__main__":
    unittest.main()
