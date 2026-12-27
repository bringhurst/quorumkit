"""Run three local voters. Can each cashier read the new name?

Give each process a name, log directory, TLS directory and run file.
The voters talk directly to one another. Keep all three running until
we have a line from each. Never deploy these temporary identities.
"""

import asyncio
import socket
import subprocess
import sys
from collections.abc import AsyncIterator
from contextlib import ExitStack, asynccontextmanager, suppress
from pathlib import Path
from tempfile import TemporaryDirectory

PEERS = ("a", "b", "c")


def enroll(root: Path, peers: tuple[str, ...] = PEERS) -> None:
    """Give each peer its own key and a copy of every certificate."""
    certificates = {}
    for peer in peers:
        keys = root / peer
        keys.mkdir(mode=0o700)
        result = subprocess.run(
            [
                "openssl",
                "req",
                "-new",
                "-x509",
                "-newkey",
                "ML-DSA-65",
                "-noenc",
                "-days",
                "1",
                "-subj",
                f"/CN={peer}",
                "-addext",
                "basicConstraints=CA:FALSE",
                "-keyout",
                keys / "identity.key",
            ],
            capture_output=True,
            check=False,
            timeout=5,
        )
        if result.returncode:
            raise RuntimeError(result.stderr.decode(errors="replace"))

        certificates[peer] = result.stdout

    with ExitStack() as stack:
        routes = []
        for peer in peers:
            listener = stack.enter_context(socket.socket())
            listener.bind(("127.0.0.1", 0))
            port = listener.getsockname()[1]
            routes.append(f"127.0.0.1 {port} {peer}.pem {peer}\n")

        for peer in peers:
            keys = root / peer
            (keys / "peers").write_text("".join(routes), encoding="ascii")
            for name, cert in certificates.items():
                (keys / f"{name}.pem").write_bytes(cert)


async def report(peer: str, voter: asyncio.subprocess.Process) -> str:
    assert voter.stdout is not None
    line = await voter.stdout.readline()
    if not line.endswith(b"\n"):
        raise RuntimeError(f"Voter {peer} stopped before reporting")

    return line[:-1].decode()


@asynccontextmanager
async def launch(
    programs: dict[str, list[str]], root: Path
) -> AsyncIterator[dict[str, asyncio.subprocess.Process]]:
    """Keep the voters running until the caller has checked their reports."""
    running = root / "running"
    running.touch()
    voters: dict[str, asyncio.subprocess.Process] = {}
    try:
        for peer, command in programs.items():
            voters[peer] = await asyncio.create_subprocess_exec(
                *command,
                peer,
                root / f"log-{peer}",
                root / peer,
                running,
                stdin=asyncio.subprocess.DEVNULL,
                stdout=asyncio.subprocess.PIPE,
                limit=1024,
            )

        yield voters

        running.unlink()
        for peer, voter in voters.items():
            assert voter.stdout is not None
            if await voter.stdout.read(1) or await voter.wait() != 0:
                raise RuntimeError(f"Voter {peer} failed")
    finally:
        for voter in voters.values():
            if voter.returncode is None:
                with suppress(ProcessLookupError):
                    voter.kill()

        for voter in voters.values():
            # Drain a full pipe so asyncio can reap a failed child.
            assert voter.stdout is not None
            while await voter.stdout.read(65536):
                pass
            await voter.wait()


async def reports(
    voters: dict[str, asyncio.subprocess.Process],
) -> dict[str, str]:
    async with asyncio.TaskGroup() as group:
        names = {
            peer: group.create_task(report(peer, voter))
            for peer, voter in voters.items()
        }

    return {peer: name.result() for peer, name in names.items()}


async def run(programs: dict[str, list[str]], root: Path) -> dict[str, str]:
    async with launch(programs, root) as voters:
        return await reports(voters)


async def main() -> None:
    if len(sys.argv) < 2:
        raise SystemExit("Usage: voters.py PROGRAM [ARG ...]")

    with TemporaryDirectory() as directory:
        root = Path(directory)
        enroll(root)
        async with asyncio.timeout(30):
            names = await run({peer: sys.argv[1:] for peer in PEERS}, root)

    for peer in PEERS:
        print(f"{peer}: {names[peer]}")


if __name__ == "__main__":
    asyncio.run(main())
