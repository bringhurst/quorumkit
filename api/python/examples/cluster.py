"""Start three Raft voters and print the name each one applied.

Run `python3 cluster.py PROGRAM [ARG ...]`. Each copy gets two more
arguments: its peer name and a private directory. Only the launcher holds
the other ends of the pipes. Use the pipe to identify the sender and swap
the destination byte for that name before forwarding the packet.
"""

import asyncio
import struct
import sys
from contextlib import suppress
from pathlib import Path
from tempfile import TemporaryDirectory

PEERS = (b"a", b"b", b"c")
HEADER = struct.Struct("!ccQI")  # kind, peer, call number, byte count
LIMIT = 1024 * 1024


async def route(
    sender: bytes,
    source: asyncio.StreamReader,
    pipes: dict[bytes, asyncio.StreamWriter],
    names: dict[bytes, str],
) -> None:
    """Forward requests and replies until every voter has applied a name."""
    while True:
        header = await source.readexactly(HEADER.size)
        kind, peer, call, size = HEADER.unpack(header)
        if size > LIMIT:
            raise ValueError("Packet too large")

        data = await source.readexactly(size)
        if kind == b"D":
            if sender in names or peer != sender or call != 0:
                raise ValueError("Unexpected result")

            names[sender] = data.decode()
            if len(names) == len(PEERS):
                return
            continue

        if kind not in (b"Q", b"R") or peer not in pipes or peer == sender:
            raise ValueError("Invalid route")

        target = pipes[peer]
        target.write(HEADER.pack(kind, sender, call, size) + data)
        await target.drain()


async def run(program: list[str], root: Path) -> dict[bytes, str]:
    """Keep the leader running until the last follower reports its name."""
    voters: dict[bytes, asyncio.subprocess.Process] = {}
    pipes: dict[bytes, asyncio.StreamWriter] = {}
    names: dict[bytes, str] = {}
    try:
        for peer in PEERS:
            name = peer.decode()
            voter = await asyncio.create_subprocess_exec(
                *program,
                name,
                root / name,
                stdin=asyncio.subprocess.PIPE,
                stdout=asyncio.subprocess.PIPE,
            )
            voters[peer] = voter
            assert voter.stdin is not None
            pipes[peer] = voter.stdin

        async with asyncio.TaskGroup() as tasks:
            routes = []
            for peer, voter in voters.items():
                assert voter.stdout is not None
                routes.append(
                    tasks.create_task(route(peer, voter.stdout, pipes, names))
                )

            await asyncio.wait(routes, return_when=asyncio.FIRST_COMPLETED)
            for task in routes:
                task.cancel()

        # Stop reading before a voter can close its pipe. A closed pipe
        # during routing means we lost a peer before its work was done.
        for pipe in pipes.values():
            pipe.write(HEADER.pack(b"S", b"-", 0, 0))
            await pipe.drain()

        for peer, voter in voters.items():
            if await voter.wait() != 0:
                raise RuntimeError(f"Voter {peer.decode()} failed")

        return names
    finally:
        for pipe in pipes.values():
            pipe.close()

        for voter in voters.values():
            if voter.returncode is None:
                with suppress(ProcessLookupError):
                    voter.kill()
            # A child can fill the reader just as another child fails.
            # asyncio waits for the pipe to drain before it reaps the child.
            assert voter.stdout is not None
            while await voter.stdout.read(65536):
                pass

            await voter.wait()


async def main() -> None:
    if len(sys.argv) < 2:
        raise SystemExit("Usage: cluster.py PROGRAM [ARG ...]")

    with TemporaryDirectory() as directory:
        async with asyncio.timeout(30):
            names = await run(sys.argv[1:], Path(directory))

    for peer in PEERS:
        print(f"{peer.decode()}: {names[peer]}")


if __name__ == "__main__":
    asyncio.run(main())
