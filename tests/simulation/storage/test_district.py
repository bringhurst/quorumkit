"""Change one observation at a time and replay the district without a voter."""

import subprocess
from dataclasses import asdict, replace
from pathlib import Path

import pytest
from district import HOSTS, SAVED, compare, metrics
from replay import CHECKER, ROOT, Event, copies, recording, replay, report


def test_six_views() -> None:
    paths = [
        SAVED / host / f"{view}.case"
        for host in HOSTS
        for view in ("caller", "operator")
    ]
    for path, (header, checks) in zip(paths, replay(paths), strict=True):
        assert header == f"registry2 {path.parent.name} {path.stem}"
        compare(path, SAVED / "model" / path.name)
        if path.stem == "operator":
            assert set(asdict(checks).values()) == {"pass"}, checks
            assert (
                metrics(path) == "reply ticks [10, 2, 10], resume 99 ticks, "
                "18 disk saves, 31 repair bytes"
            )
            continue

        assert checks.receipts == "pass"
        assert checks.lists == "pass"
        for claim, result in asdict(checks).items():
            if claim not in ("receipts", "lists"):
                assert result.startswith("missing"), claim


def test_inventory_must_follow_the_last_change() -> None:
    _, events = recording(SAVED / "model/operator.case")

    # Report disk 1 in revision 1, before the retirement in revision 2.
    # It still holds the same bytes when the delete arrives.
    retire, inventory = events[96:98]
    assert retire.fields[5:] == ["retire", "7", "3", "2"]
    assert inventory.fields[:3] == ["7", "2", "1"]
    events[96] = Event(97, "inventory", ["7", "1", *inventory.fields[2:]])
    events[97] = replace(retire, tick=98)

    assert report(copies, events) == "missing tick 101 inventory 1"


def test_changed_fact(tmp_path: Path) -> None:
    header, *lines = (
        (SAVED / "model/operator.case").read_text(encoding="utf-8").splitlines()
    )
    tape = [line.split(" ", 1)[1] for line in lines]

    # Keep the recorder's sequence contiguous when changing a delivery.
    def move(event: str, before: str) -> list[str]:
        changed = tape.copy()
        changed.remove(event)
        changed.insert(changed.index(before), event)
        return changed

    def replace(old: str, new: str) -> list[str]:
        changed = tape.copy()
        changed[changed.index(old)] = new
        return changed

    bob = "reply 42 1 Shirley 7 1"
    duplicate = tape.copy()
    duplicate.insert(duplicate.index(bob), bob)

    initial = "raft a 1 1 put 7 row 12 4 segment 1 0 0 1 1,2,3"
    merged = "raft a 1 3 put 13 activate 52 segment 3 0 0 1 1,2,4"
    split = (
        "raft a 1 2 put 10 intent 51 0 7,8,10,11,12 12:4:7:1 12:0:11:2,0:4:12:2"
    )
    variants = {
        "duplicate": duplicate,
        "delayed": move("reply 41 14 Steve 7 0", "end"),
        "conflict": replace(bob, "reply 42 1 Shirley 7 0"),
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
            "read 2 13 43 14 Glen 13 0",
            "read 2 13 43 14 Glen 13 0,42 1 Shirley 13 1",
        ),
        "overlap": replace(split, split.replace("12:0:11", "12:1:11")),
        "children": replace(split, split.replace("11:2,0:4:12", "12:2,0:4:11")),
        "grant": replace("grant 0 7 1 90", "grant 0 8 1 90"),
        "origin": replace(initial, initial.replace("0 0 1", "0 7 1")),
        "writer": replace(initial, initial.replace("0 0 1", "0 0 2")),
        "roster_change": replace(merged, merged.replace("1,2,4", "1,2,3")),
        "duplicate_disk": replace(merged, merged.replace("1,2,4", "1,2,2")),
        "admission": replace("accept 41 14 7 1 90", "accept 41 1 7 1 90"),
        "disk": replace("save 3 42 1 Shirley 7 1", "save 3 42 1 Gale 7 1"),
        "reuse": replace("call 43 14 Glen", "call 41 14 Glen"),
        "double": replace("reserve 4 62 busy", "reserve 4 62 granted"),
        "delete": replace("erase 7 2 3", "erase 7 1 3"),
        "wrong": replace(
            "read 2 7 41 14 Steve 7 0,42 1 Shirley 7 1",
            "read 2 7 41 14 Steve 7 0,42 1 Gale 7 1",
        ),
    }

    paths = []
    for name, variant in variants.items():
        path = tmp_path / name
        events = [f"{tick} {entry}" for tick, entry in enumerate(variant, 1)]
        path.write_text("\n".join([header, *events]) + "\n", encoding="utf-8")
        paths.append(path)

    # An unmarked loss also leaves a hole in the operator's tape.
    dropped = tmp_path / "dropped"
    remaining = [line for line in lines if not line.startswith("58 ")]
    dropped.write_text("\n".join([header, *remaining]), encoding="utf-8")
    paths.append(dropped)

    checks = {
        path.name: result
        for path, (_, result) in zip(paths, replay(paths), strict=True)
    }
    for legal in ("duplicate", "delayed"):
        assert set(asdict(checks[legal]).values()) == {"pass"}, checks[legal]

    assert checks["conflict"].receipts == "fail ticks 42,93 request 42"
    assert "stale" in checks["stale"].ownership
    for incomplete in ("gap", "dropped"):
        assert checks[incomplete].ownership == "missing link at 58"

    gap = checks["dropped"]
    for result in (gap.journal, gap.spares, gap.copies):
        assert result == "missing source event at 58"

    assert checks["early"].issue == "fail tick 39 disk 3 length 1"
    assert checks["missing"].issue == "missing ACK at 42"
    assert checks["unseen"].issue == "missing issue at 32"
    assert checks["sealed"].issue == "fail tick 61 issue after seal"
    assert checks["suffix"].receipts == "fail ticks 160,161 request 42"
    for name in ("early", "missing"):
        assert checks[name].lists == "pass"

    assert checks["wrong"].lists == "fail ticks 159,160 log 7 offset 1"
    assert checks["wrong"].receipts.startswith("fail")
    assert checks["lineage"].lineage == "fail tick 136 key 1"
    assert checks["reuse"].receipts == "fail tick 147 request 41 reused"
    assert checks["disk"].journal == "fail tick 41 wrong charge on disk 3"
    assert checks["roster"].journal == "fail tick 74 incomplete prepare roster"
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
        assert checks[change].journal == f"fail tick {problem}"

    assert checks["double"].spares == "fail tick 89 expected busy for 62"
    assert checks["delete"].copies == "fail tick 101 stale delete"


@pytest.mark.parametrize(
    "text",
    ["registry1 model caller\n1 end", "registry2 model operator\n1 pause 2"],
)
def test_unusable_tapes(tmp_path: Path, text: str) -> None:
    path = tmp_path / "bad.case"
    path.write_text(text, encoding="utf-8")
    with pytest.raises(ValueError):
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
    assert result.returncode != 0
