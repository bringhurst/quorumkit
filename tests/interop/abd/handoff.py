"""Can a late acknowledgment finish a new write after a restart?

A and B both write with counter one. B wins the tie. Deliver a packet
from the previous host at each restart. Check the exact packets and
published images against the predicted counters at every handoff.
See Lynch and Shvartsman, Robust Emulation of Shared Memory, section 4.
"""

import fcntl
import os
import struct
import subprocess
import sys
import zlib
from collections.abc import Generator
from contextlib import contextmanager
from pathlib import Path

import pytest

from quorumkit import abd

if sys.version_info >= (3, 12):
    from typing import override
else:
    from typing_extensions import override

WORK = Path(__file__).resolve().parent
BOARDS = abd.Options(name=b"doors", peers=2, writer="all", initial=b"Gale")
FIRST = Path("first")
SECOND = Path("second")
FEATHER = "羽".encode()
GOOSE = "鵝".encode()
BINARY = b"\0\xff"
LARGE = b"\xff" * 65536


def word(n: int) -> bytes:
    return struct.pack(">Q", n)


def field(data: bytes) -> bytes:
    return struct.pack(">I", len(data)) + data


def header(version: bytes, peer: int) -> bytes:
    return (
        field(version)
        + field(b"doors")
        + word(2)
        + word(2**64 - 1)
        + field(b"bytes")
        + field(b"Gale")
        + word(peer)
    )


def check_image(
    peer: int,
    generation: int,
    sequence: int,
    reserved: int,
    counter: int,
    writer: int,
    value: bytes,
) -> None:
    body = (
        header(b"AbdDisk1", peer)
        + word(generation)
        + word(sequence)
        + word(reserved)
        + word(counter)
        + word(writer)
        + field(value)
    )
    expected = word(generation) + body + word(zlib.adler32(body))
    path = (FIRST, SECOND)[peer] / "image"
    assert path.read_bytes() == expected, (path, generation)


def check_packet(
    name: str, sender: int, kind: int, owner: int, sequence: int, *fields: bytes
) -> None:
    request = bytes([kind]) + word(owner) + word(sequence)
    expected = header(b"Abd1", sender) + request + b"".join(fields)
    assert Path(name).read_bytes() == expected, name


class Disk(abd.Store):
    """Clean process handoff only. The caller holds the directory lock."""

    def __init__(self, directory: Path) -> None:
        super().__init__()
        self.path = directory / "image"

    @override
    def load(self) -> abd.Image | None:
        if not self.path.exists():
            return None

        data = self.path.read_bytes()
        return abd.Image(int.from_bytes(data[:8], "big"), data[8:])

    @override
    def save(self, image: abd.Image) -> None:
        current = self.load()
        assert image.generation == (current.generation + 1 if current else 1)

        next_image = self.path.with_name("next")
        next_image.write_bytes(word(image.generation) + image.data)
        next_image.replace(self.path)


@contextmanager
def locked() -> Generator[None, None, None]:
    # C++ and Java take these locks themselves. Hold them across the
    # Python calls and for the lifetime of each C and Rust child.
    with (FIRST / "lock").open("a") as a, (SECOND / "lock").open("a") as b:
        for file in a, b:
            fcntl.lockf(file, fcntl.LOCK_EX | fcntl.LOCK_NB)
        yield


def packet(step: abd.Step, to: int) -> bytes:
    (message,) = step.outgoing
    assert message.to == to
    return message.data


def race() -> None:
    with (
        BOARDS.create(0, Disk(FIRST)) as a,
        BOARDS.create(1, Disk(SECOND)) as b,
    ):
        left = a.begin_write(b"")
        right = b.begin_write(FEATHER)
        report_a = a.receive(1, packet(right, 0))
        report_b = b.receive(0, packet(left, 1))
        copy_a = a.receive(1, packet(report_b, 0))
        copy_b = b.receive(0, packet(report_a, 1))

        ack = a.receive(1, packet(copy_b, 0))
        assert b.receive(0, packet(ack, 1)).completed == abd.WriteReceipt(
            abd.Request(1, 1), abd.Tag(1, 1)
        )

        late = b.receive(0, packet(copy_a, 1))
        Path("late-ack").write_bytes(packet(late, 0))


def read() -> None:
    with (
        BOARDS.reopen(0, Disk(FIRST)) as a,
        BOARDS.reopen(1, Disk(SECOND)) as b,
    ):
        ack = a.receive(1, Path("empty-copy").read_bytes())
        assert b.receive(0, packet(ack, 1)).completed is None

        query = a.begin_read()
        report = b.receive(0, packet(query, 1))
        copy = a.receive(1, packet(report, 0))
        ack = b.receive(0, packet(copy, 1))
        assert a.receive(1, packet(ack, 0)).completed == abd.ReadResult(
            abd.Request(0, 4), abd.Tag(5, 1), b""
        )


def test_handoff(tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    monkeypatch.chdir(tmp_path)
    sdk = Path(os.environ["QUORUMKIT_NATIVE"]).parent.parent
    FIRST.mkdir()
    SECOND.mkdir()

    with locked():
        race()
    check_image(0, 4, 1, 1, 1, 1, FEATHER)
    check_image(1, 3, 1, 1, 1, 1, FEATHER)
    check_packet("late-ack", 1, 4, 0, 1, word(1), word(0), word(1), word(1))

    subprocess.run([WORK / "native/abd_exchange", "writers"], check=True)
    check_image(0, 6, 2, 2, 2, 0, GOOSE)
    check_image(1, 6, 2, 3, 3, 1, BINARY)
    check_packet("late-copy", 1, 3, 1, 2, word(3), word(1), field(BINARY))

    with locked():
        subprocess.run([WORK / "native/ack"], check=True)
        check_image(0, 7, 2, 2, 3, 1, BINARY)
        check_packet("old-ack", 0, 4, 1, 2, word(3), word(1), word(3), word(1))

        subprocess.run([WORK / "target/debug/writer"], check=True)
        check_image(0, 7, 2, 2, 3, 1, BINARY)
        check_image(1, 8, 3, 4, 4, 1, LARGE)
        check_packet("large-copy", 1, 3, 1, 3, word(4), word(1), field(LARGE))

    subprocess.run(
        [
            "java",
            "--enable-native-access=ALL-UNNAMED",
            f"-Djava.library.path={sdk}/lib",
            "-cp",
            f"{sdk}/quorumkit-all.jar:{WORK}",
            "org.quorumkit.abd.SignHandoff",
        ],
        check=True,
    )
    check_image(0, 9, 3, 2, 4, 1, LARGE)
    check_image(1, 10, 4, 5, 5, 1, b"")
    check_packet("empty-copy", 1, 3, 1, 4, word(5), word(1), field(b""))

    with locked():
        read()
    check_image(0, 11, 4, 2, 5, 1, b"")
    check_image(1, 10, 4, 5, 5, 1, b"")
    print("Python -> C++ -> C -> Rust -> Java -> Python: tag (5, 1)")
