"""Read the printed commands and check the three disks they leave behind."""

import os
import re
import signal
import socket
import struct
import subprocess
from collections import Counter
from contextlib import ExitStack
from pathlib import Path

from records import recovery_store, sized


def commands(page: Path) -> str:
    shell = re.finditer(
        r"^```sh\n(.*?)^```$", page.read_text(encoding="utf-8"), re.M | re.S
    )
    # Use the moved SDK and compiled examples. Leave the temporary
    # directory for pytest so we can inspect every disk after shutdown.
    lines = "".join(block.group(1) for block in shell).splitlines()
    start = lines.index('archive="$work/sdk/bin/quorumkit-archive"')
    stop = lines.index('rm -rf "$work"')
    steps = "\n".join(lines[start:stop])

    # Reserve distinct loopback ports through selection. The guide
    # generates the TLS roster and starts all three listeners itself.
    with ExitStack() as stack:
        for port in (17401, 17402, 17403):
            listener = stack.enter_context(socket.socket())
            listener.bind(("127.0.0.1", 0))
            address = int(listener.getsockname()[1])
            steps = steps.replace(f"127.0.0.1 {port} ", f"127.0.0.1 {address} ")
    return 'set -euo pipefail\numask 077\nwork="$1"\n' + steps


def run(root: Path, script: str) -> list[str]:
    with subprocess.Popen(
        ["bash", "-c", script, "recovery", root],
        cwd=root,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        start_new_session=True,
    ) as shell:
        try:
            output, errors = shell.communicate(timeout=90)
        except subprocess.TimeoutExpired:
            # All children of this shell run in our own session. A failed
            # drill must not leave a voter listening during another test.
            os.killpg(shell.pid, signal.SIGKILL)
            shell.communicate()
            raise
        assert shell.returncode == 0, (output, errors)
    return output.splitlines()


def test_recovery_guide(tmp_path: Path) -> None:
    sdk = Path(os.environ["QUORUMKIT_NATIVE"]).parent.parent
    client = Path(os.environ["QUORUMKIT_RECOVERY_CLIENT"])
    (tmp_path / "sdk").symlink_to(sdk)
    (tmp_path / "client").symlink_to(client)
    lines = run(tmp_path, commands(Path("recover-book.md")))
    assert lines[0] == "fees at 3, total 9"
    assert lines.count("fees at 3 to fees-east at 1") == 1
    assert lines.count("Local reply 7, total 9") == 1

    result = lines[lines.index("b ready at 4, total 9") :]
    assert len(result) == 12
    for start, message in ((1, "ready at 6, total 9"), (8, "saved 10")):
        assert Counter(result[start : start + 3]) == Counter(
            f"{p} {message}" for p in "abc"
        )
    assert result[4] in {"b quorum read 9", "c quorum read 9"}
    assert set(result[5:7]) == {"b reply 7, total 10", "c reply 7, total 10"}
    assert result[7] == "a reply 7, total 10"
    assert result[11] in {f"{p} quorum read 10" for p in "abc"}

    # The offline seed started with index 1. The first live opening took
    # index 2, the edits took 3 through 6, then an opening and payment 43.
    header = b"QKRI\x01" + sized(b"fees-east") + sized(b"receipts/1")
    image = (tmp_path / "east/seed/quorumkit/image").read_bytes()
    term, index = struct.unpack_from(">QQ", image, 4 + len(header))
    assert term >= 4 and index == 8
    book = bytes([3, 41, 7, 7, 42, 2, 9, 43, 1, 10])
    for name in "abc":
        recovery_store(tmp_path, name, term, index, "abc", book, seed="east")
