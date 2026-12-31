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
from contextlib import contextmanager, nullcontext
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
LANGUAGES = ("C", "C++", "Java", "Python", "Rust")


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
def locked(directory: Path) -> Generator[None, None, None]:
    # C++ and Java take this lock themselves. Hold it across the
    # Python calls and for the lifetime of each C and Rust child.
    with (directory / "lock").open("a") as file:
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


@pytest.fixture
def programs(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch
) -> dict[str, list[str]]:
    monkeypatch.chdir(tmp_path)
    FIRST.mkdir()
    SECOND.mkdir()

    sdk = Path(os.environ["QUORUMKIT_NATIVE"]).parent.parent
    return {
        "C": [str(WORK / "native/ack")],
        "C++": [str(WORK / "native/abd_exchange")],
        "Rust": [str(WORK / "target/debug/writer")],
        "Java": [
            "java",
            "--enable-native-access=ALL-UNNAMED",
            f"-Djava.library.path={sdk}/lib",
            "-cp",
            f"{sdk}/quorumkit-all.jar:{WORK}",
            "org.quorumkit.abd.SignHandoff",
        ],
    }


def test_handoff(programs: dict[str, list[str]]) -> None:
    with locked(FIRST), locked(SECOND):
        race()
    check_image(0, 4, 1, 1, 1, 1, FEATHER)
    check_image(1, 3, 1, 1, 1, 1, FEATHER)
    check_packet("late-ack", 1, 4, 0, 1, word(1), word(0), word(1), word(1))

    subprocess.run([*programs["C++"], "writers"], check=True)
    check_image(0, 6, 2, 2, 2, 0, GOOSE)
    check_image(1, 6, 2, 3, 3, 1, BINARY)
    check_packet("late-copy", 1, 3, 1, 2, word(3), word(1), field(BINARY))

    with locked(FIRST), locked(SECOND):
        subprocess.run(programs["C"], check=True)
        check_image(0, 7, 2, 2, 3, 1, BINARY)
        check_packet("old-ack", 0, 4, 1, 2, word(3), word(1), word(3), word(1))

        subprocess.run(programs["Rust"], check=True)
        check_image(0, 7, 2, 2, 3, 1, BINARY)
        check_image(1, 8, 3, 4, 4, 1, LARGE)
        check_packet("large-copy", 1, 3, 1, 3, word(4), word(1), field(LARGE))

    subprocess.run(programs["Java"], check=True)
    check_image(0, 9, 3, 2, 4, 1, LARGE)
    check_image(1, 10, 4, 5, 5, 1, b"")
    check_packet("empty-copy", 1, 3, 1, 4, word(5), word(1), field(b""))

    with locked(FIRST), locked(SECOND):
        read()
    check_image(0, 11, 4, 2, 5, 1, b"")
    check_image(1, 10, 4, 5, 5, 1, b"")
    print("Python -> C++ -> C -> Rust -> Java -> Python: tag (5, 1)")


def serve(host: str, programs: dict[str, list[str]], step: abd.Step) -> bytes:
    """Reopen A for one request from B. Close it before B sees the reply."""
    request = packet(step, 0)
    Path("request").write_bytes(request)
    response = Path("response")
    response.unlink(missing_ok=True)

    # The C++ and Java hosts take the same file lock on open.
    with nullcontext() if host in ("C++", "Java") else locked(FIRST):
        if host == "Python":
            with BOARDS.reopen(0, Disk(FIRST)) as a:
                response.write_bytes(packet(a.receive(1, request), 1))
        else:
            subprocess.run([*programs[host], "serve"], check=True, timeout=10)

    return response.read_bytes()


@pytest.mark.parametrize("writer", LANGUAGES)
@pytest.mark.parametrize("reader", LANGUAGES)
def test_pair(programs: dict[str, list[str]], writer: str, reader: str) -> None:
    # Exercise the largest value with both zero and non-UTF-8 bytes. A
    # fresh register per pair gives B sequence 1 and the first counter.
    value = bytes(range(256)) * 256
    tag = word(1) + word(1)
    with locked(SECOND), BOARDS.create(1, Disk(SECOND)) as b:
        with locked(FIRST), BOARDS.create(0, Disk(FIRST)) as a:
            query = b.begin_write(value)
            report = a.receive(1, packet(query, 0))
            copy = b.receive(0, packet(report, 1))

        ack = serve(writer, programs, copy)
        check_packet("request", 1, 3, 1, 1, tag, field(value))
        check_packet("response", 0, 4, 1, 1, tag, tag)
        check_image(0, 2, 0, 0, 1, 1, value)
        assert b.receive(0, ack).completed == abd.WriteReceipt(
            abd.Request(1, 1), abd.Tag(1, 1)
        )

    # B has the same value. Check A's actual report before letting B
    # select a value so a stale A cannot pass on B's own copy alone.
    with locked(SECOND), BOARDS.reopen(1, Disk(SECOND)) as b:
        answer = serve(reader, programs, b.begin_read())
        check_packet("request", 1, 1, 1, 2)
        check_packet("response", 0, 2, 1, 2, tag, field(value))

        write_back = b.receive(0, answer)
        with locked(FIRST), BOARDS.reopen(0, Disk(FIRST)) as a:
            reply = a.receive(1, packet(write_back, 0))

        assert b.receive(0, packet(reply, 1)).completed == abd.ReadResult(
            abd.Request(1, 2), abd.Tag(1, 1), value
        )

    # Copying the same tag again must leave A's generation alone.
    check_image(0, 2, 0, 0, 1, 1, value)
    check_image(1, 4, 2, 1, 1, 1, value)
