"""Can every choice of three languages agree on the name of the Moon?"""

import asyncio
import sys
from itertools import combinations
from pathlib import Path
from tempfile import TemporaryDirectory

from voters import PEERS, enroll, run


async def main(sdk: Path, consumer: Path) -> None:
    voters = {
        "C": [str(consumer / "vote/peer_c")],
        "C++": [str(consumer / "moon/peer_cpp")],
        "Java": [
            "java",
            "--enable-native-access=ALL-UNNAMED",
            f"-Djava.library.path={sdk}/lib",
            "-cp",
            f"{sdk}/quorumkit-all.jar:.",
            "MoonPeer",
        ],
        "Python": [sys.executable, "-I", "-Werror", "peer.py"],
        "Rust": ["./target/debug/examples/peer"],
    }

    for languages in combinations(voters, 3):
        print(*languages, flush=True)
        programs = dict(zip(PEERS, (voters[name] for name in languages), strict=True))
        with TemporaryDirectory(prefix="Raft voters ") as directory:
            root = Path(directory)
            enroll(root)
            async with asyncio.timeout(30):
                names = await run(programs, root)

            assert names == {peer: f"{peer}: Steve" for peer in PEERS}, names
            for peer in PEERS:
                assert (root / f"log-{peer}/quorumkit/identity.v1").is_file()


if __name__ == "__main__":
    asyncio.run(main(Path(sys.argv[1]), Path(sys.argv[2])))
