"""Grow from one voter to five, then send four home. Can A reopen alone?"""

import asyncio
import shutil
import sys
from pathlib import Path
from tempfile import TemporaryDirectory

import backup_pairs
import pytest
import recovery
from records import (
    check_removals,
    check_snapshot,
    check_store,
    check_transfer,
    history,
    record,
)
from voters import enroll, launch, report, reports

from quorumkit import raft

PEERS = tuple("abcde")


async def view(leader: asyncio.subprocess.Process, expected: str) -> int:
    line = await report("a", leader)
    group, term, rest = line.split(" ", 2)
    assert group == "registry" and rest == expected, line
    assert int(term) > 0, line
    return int(term)


async def position(
    leader: asyncio.subprocess.Process, term: int, index: int
) -> str:
    line = await report("a", leader)
    assert line == f"registry {term} {index}", line
    return line


async def resize(root: Path, programs: dict[str, list[str]]) -> str:
    growing = root / "growing"
    growing.touch()
    commands = {
        peer: [*command, str(growing)] for peer, command in programs.items()
    }
    async with launch(commands, root) as voters:
        # Each promotion writes a joint entry and a final entry (Raft §6).
        a = voters["a"]
        term = await view(a, "0 2 a")
        await position(a, term, 4)
        for index, names in [(4, "ab"), (6, "abc"), (8, "abcd")]:
            assert await view(a, f"{index} {index} {names}") == term
            await position(a, term, index + 2)

            if names == "abc":
                # D got a vote at index 8. The rejected edit must leave
                # index 9 for the joint entry from the next approval.
                assert await report("a", a) == "stale abc"

        # A needs three votes for Shirley. Wait for all five applications
        # before allowing A to take the first voter out of the group.
        edits = await reports(voters)
        assert edits == dict.fromkeys(PEERS, "SteveShirley"), edits
        growing.unlink()

        assert await view(a, "10 11 abcde") == term
        removed = await position(a, term, 13)
        for index, names in [(13, "abcd"), (15, "abc"), (17, "ab")]:
            assert await view(a, f"{index} {index} {names}") == term
            removed = await position(a, term, index + 2)

        assert await view(a, "19 19 a") == term

    entries = history(term)
    saved = {peer: check_store(root, peer, entries) for peer in PEERS}
    check_removals(saved)
    return removed


def files(disk: Path) -> dict[Path, bytes]:
    return {
        path.relative_to(disk): path.read_bytes()
        for path in disk.rglob("*")
        if path.is_file()
    }


async def reopen(
    root: Path, command: list[str], removed: str, *, snapshot: bool = False
) -> int:
    group, term, index = removed.split()
    program = {"a": [*command, "snapshot" if snapshot else "reopen"]}
    disk = root / "log-b"
    expected = files(disk)
    async with launch(program, root, group, term, index, str(disk)) as voters:
        a = voters["a"]
        assert await report("a", a) == "SteveShirley"
        later = await view(a, "19 20 a")
        assert later > int(term)
        recovered = await report("a", a)
        assert recovered == "SteveShirleyGus", recovered

    if snapshot:
        check_snapshot(root, later, restarted=False)
    else:
        entries = history(int(term))
        entries.extend([record(later, 1, b""), record(later, 2, b"Gus")])
        check_store(root, "a", entries)

    # Retirement must leave every byte of B's vote, snapshot and log in
    # place. A later start must fail before it can apply any command.
    expected[Path("quorumkit/retired.v1")] = expected.pop(
        Path("quorumkit/identity.v1")
    )
    assert files(disk) == expected
    edits: list[raft.Entry] = []
    with (
        pytest.raises(OSError, match="Cannot open"),
        raft.Peer(group, "b", disk, apply=edits.append),
    ):
        pytest.fail("The retired voter reopened")
    assert not edits
    assert files(disk) == expected
    return later


async def restore(root: Path, command: list[str], term: int) -> None:
    # The saved state alone stops at Shirley. A read through index 21
    # needs the first surviving command and a new leader to commit it.
    program = {"a": [*command, "restore"]}
    async with launch(program, root, "registry", str(term), "21") as voters:
        assert await report("a", voters["a"]) == "SteveShirleyGus"

    check_snapshot(root, term, restarted=True)


def programs(sdk: Path) -> dict[str, list[str]]:
    return {
        "C": ["./native/resize_c"],
        "C++": ["./native/resize_cpp"],
        "Java": [
            "java",
            "--enable-native-access=ALL-UNNAMED",
            f"-Djava.library.path={sdk}/lib",
            "-cp",
            f"{sdk}/quorumkit-all.jar:.",
            "org.quorumkit.raft.Resize",
        ],
        "Python": [sys.executable, "-I", "-Werror", "resize.py"],
        "Rust": ["./target/debug/resize"],
    }


async def transfer(root: Path, writer: list[str], reader: list[str]) -> None:
    """Promote B over TLS after A has dropped the first two entries."""
    enroll(root, ("a", "b"))
    pair = {"a": [*writer, "transfer"], "b": [*reader, "transfer"]}
    assert not (root / "log-b").exists()
    async with asyncio.timeout(30), launch(pair, root) as voters:
        a = voters["a"]
        term = await view(a, "2 3 a")
        await position(a, term, 5)
        assert await view(a, "5 5 ab") == term
        # Applying Gus requires a new majority after the install and
        # promotion. It also checks replay of Shirley above the cut.
        assert await reports(voters) == dict.fromkeys(pair, "SteveShirleyGus")
    check_transfer(root, term)

    # Reopen both stores in the opposite hosts. The old vote and local
    # identity stay with each disk. A new election must confirm Gus at 6.
    swapped = {"a": [*reader, "replay"], "b": [*writer, "replay"]}
    async with (
        asyncio.timeout(30),
        launch(swapped, root, "registry", str(term), "6") as voters,
    ):
        assert await reports(voters) == dict.fromkeys(
            swapped, "SteveShirleyGus"
        )


def recover(sdk: Path, root: Path, worker: str, host: str) -> None:
    """Rotate each installed host through the seed and both learner roles."""
    commands = backup_pairs.hosts(sdk)
    hosts = list(commands)
    start = hosts.index(host)
    roles = {
        peer: hosts[(start + i) % len(hosts)] for i, peer in enumerate("abc")
    }
    print("Recovery:", *roles.values(), flush=True)
    recovery.exercise(
        root, worker, {p: commands[name] for p, name in roles.items()}
    )


async def rotations(sdk: Path) -> None:
    commands = programs(sdk)
    languages = list(commands)
    for _ in commands:
        print("Leader to last learner:", *languages, flush=True)
        rotation = dict(
            zip(PEERS, (commands[name] for name in languages), strict=True)
        )
        with TemporaryDirectory(prefix="Raft resize ") as directory:
            root = Path(directory)
            enroll(root, PEERS)
            async with asyncio.timeout(30):
                removed = await resize(root, rotation)

            # Start every reader with the original 19 entries. Only one
            # process may use A's key and listen on its port at a time.
            for reader, command in commands.items():
                print("Reopen:", languages[0], "->", reader, flush=True)
                copy = root / reader
                for name in ("a", "log-a", "log-b"):
                    shutil.copytree(root / name, copy / name)

                async with asyncio.timeout(15):
                    await reopen(copy, command, removed)

            # Use the original writer to snapshot A after all readers have
            # closed. Give each reader the same cut and the same suffix.
            async with asyncio.timeout(15):
                term = await reopen(root, rotation["a"], removed, snapshot=True)

            for reader, command in commands.items():
                print("Restore:", languages[0], "->", reader, flush=True)
                copy = root / "snapshots" / reader
                for name in ("a", "log-a"):
                    shutil.copytree(root / name, copy / name)

                async with asyncio.timeout(15):
                    await restore(copy, command, term)

        languages = languages[1:] + languages[:1]
