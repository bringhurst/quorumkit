"""Grow from one voter to five, then send four home. Can A reopen alone?"""

import asyncio
import shutil
import sys
from pathlib import Path
from tempfile import TemporaryDirectory

from records import check_removals, check_store, history, record
from voters import enroll, launch, report, reports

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


async def reopen(root: Path, command: list[str], removed: str) -> None:
    group, term, index = removed.split()
    program = {"a": [*command, "reopen"]}
    async with launch(program, root, group, term, index) as voters:
        a = voters["a"]
        assert await report("a", a) == "SteveShirley"
        later = await view(a, "19 20 a")
        assert later > int(term)
        recovered = await report("a", a)
        assert recovered == "SteveShirleyGus", recovered

    entries = history(int(term))
    entries.extend([record(later, 1, b""), record(later, 2, b"Gus")])
    check_store(root, "a", entries)


async def rotations(sdk: Path) -> None:
    commands = {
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

    languages = list(commands)
    for _ in commands:
        print("Leader to last learner:", *languages, flush=True)
        programs = dict(
            zip(PEERS, (commands[name] for name in languages), strict=True)
        )
        with TemporaryDirectory(prefix="Raft resize ") as directory:
            root = Path(directory)
            enroll(root, PEERS)
            async with asyncio.timeout(30):
                removed = await resize(root, programs)

            # Start every reader with the original 19 entries. Only one
            # process may use A's key and listen on its port at a time.
            for reader, command in commands.items():
                print("Reopen:", languages[0], "->", reader, flush=True)
                copy = root / reader
                for name in ("a", "log-a"):
                    shutil.copytree(root / name, copy / name)

                async with asyncio.timeout(15):
                    await reopen(copy, command, removed)

        languages = languages[1:] + languages[:1]
