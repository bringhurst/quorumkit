"""Check the C transport against another host and an OpenSSL client."""

import socket
import struct
import subprocess
import sys
from contextlib import ExitStack, chdir
from pathlib import Path
from tempfile import TemporaryDirectory


def ports() -> list[int]:
    with ExitStack() as stack:
        listeners = [stack.enter_context(socket.socket()) for _ in range(3)]
        for listener in listeners:
            listener.bind(("127.0.0.1", 0))

        return [listener.getsockname()[1] for listener in listeners]


def enroll(peer: str, algorithm: str = "ML-DSA-65") -> None:
    Path(peer).mkdir()
    subprocess.run(
        [
            "openssl",
            "req",
            "-new",
            "-x509",
            "-newkey",
            algorithm,
            "-noenc",
            "-days",
            "1",
            "-subj",
            "/CN=" + peer,
            "-addext",
            "basicConstraints=CA:FALSE",
            "-keyout",
            peer + "/identity.key",
            "-out",
            peer + ".pem",
        ],
        check=True,
        capture_output=True,
    )


def frame(kind: bytes, sender: bytes, destination: bytes) -> bytes:
    def field(data: bytes) -> bytes:
        return struct.pack("!I", len(data)) + data

    return (
        b"QK1"
        + kind
        + field(b"night shift")
        + field(sender)
        + field(destination)
        + struct.pack("!Q", 42)
        + field(b"\xff\0\x01")
    )


def exchange(port: int, group: str, peer: str, request: bytes) -> bytes:
    result = subprocess.run(
        [
            "openssl",
            "s_client",
            "-quiet",
            "-tls1_3",
            "-verify_return_error",
            "-CAfile",
            "b.pem",
            "-cert",
            peer + ".pem",
            "-key",
            peer + "/identity.key",
            "-groups",
            group,
            "-connect",
            f"127.0.0.1:{port}",
        ],
        check=False,
        input=request,
        capture_output=True,
        timeout=5,
    )
    return result.stdout


def check(program: str, hosts: bool) -> None:
    enroll("a")
    enroll("b")
    enroll("c")
    enroll("old", "Ed25519")
    left, right, third = ports()
    roster = (
        f"127.0.0.1 {left} a.pem New York\n"
        f"127.0.0.1 {right} b.pem London\n"
        f"127.0.0.1 {third} c.pem Chicago\n"
    )
    for peer in ("a", "b", "c"):
        Path(peer, "peers").write_text(roster)
        for cert in ("a.pem", "b.pem", "c.pem", "old.pem"):
            Path(peer, cert).write_bytes(Path(cert).read_bytes())

    if hosts:
        subprocess.run([program], check=True, timeout=15)
        return

    Path("c/peers").write_text(
        f"127.0.0.1 {left} a.pem New York\n127.0.0.1 {right} c.pem London\n"
    )
    subprocess.run([program, "a", "b"], check=True, timeout=12)

    enroll("outsider")
    request = frame(b"Q", b"New York", b"London")
    server = subprocess.Popen([program, "serve", "b"], stdout=subprocess.PIPE)
    try:
        assert server.stdout and server.stdout.readline() == b"ready\n"
        for group in ("X25519", "P-256", "SecP256r1MLKEM768"):
            assert not exchange(right, group, "a", request), group

        for peer in ("outsider", "old", "c"):
            assert not exchange(right, "X25519MLKEM768", peer, request), peer

        for bad_frame in (
            request.replace(b"QK1Q", b"QK0Q"),
            request.replace(b"QK1Q", b"QK1R"),
            request.replace(b"London", b"Lisbon"),
            request[:-7] + struct.pack("!I", 68 * 1024 * 1024 + 1),
            request.replace(struct.pack("!Q", 42), bytes(8)),
        ):
            assert not exchange(right, "X25519MLKEM768", "a", bad_frame)

        reply = frame(b"R", b"London", b"New York")
        for group in ("X25519MLKEM768", "SecP384r1MLKEM1024"):
            assert exchange(right, group, "a", request) == reply, group
        assert server.wait(timeout=5) == 0
    finally:
        server.kill()
        server.communicate()

    for bad in (
        roster.replace("b.pem", "a.pem"),
        roster.replace("b.pem", "old.pem"),
        roster.replace("b.pem", "../b.pem"),
        roster.replace("London", "New York"),
        roster.replace("London", "London\0East"),
        roster.replace(str(right), "65536"),
        roster.rstrip(),
        roster + "x" * 1024,
    ):
        Path("a/peers").write_text(bad)
        subprocess.run([program, "reject", "a"], check=True, timeout=5)


if __name__ == "__main__":
    binary = str(Path(sys.argv[1]).resolve())
    with TemporaryDirectory() as directory, chdir(directory):
        check(binary, sys.argv[2:] == ["--hosts"])
