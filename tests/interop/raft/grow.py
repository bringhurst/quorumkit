"""Grow from one voter to five, then send four home. Can A reopen alone?"""

import asyncio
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


async def resize(root: Path, programs: dict[str, list[str]]) -> None:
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

    # The language that ran B gets A's log, key and last reply. It must
    # read through the removal before it can post the next appointment.
    reopen = {"a": [*programs["b"], "reopen"]}
    async with launch(reopen, root, *removed.split()) as voters:
        a = voters["a"]
        assert await report("a", a) == "SteveShirley"
        later = await view(a, "19 20 a")
        assert later > term
        recovered = await report("a", a)
        assert recovered == "SteveShirleyGus", recovered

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
                await resize(root, programs)

        languages = languages[1:] + languages[:1]
