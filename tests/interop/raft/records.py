"""Did the five callers save both voter lists at every change?

Build the expected braft records from the test script alone. The first
edit precedes all promotions. Every learner must copy it to see the next.
"""

import struct
import zlib
from pathlib import Path


def sized(data: bytes) -> bytes:
    return struct.pack(">I", len(data)) + data


def crc32c(data: bytes) -> int:
    crc = 0xFFFFFFFF
    for byte in data:
        crc ^= byte
        for _ in range(8):
            crc = (crc >> 1) ^ (0x82F63B78 if crc & 1 else 0)

    return crc ^ 0xFFFFFFFF


def record(term: int, kind: int, data: bytes) -> bytes:
    header = struct.pack(">QBBHII", term, kind, 1, 0, len(data), crc32c(data))
    return header + struct.pack(">I", crc32c(header)) + data


def configuration(term: int, new: str, old: str = "") -> bytes:
    # ConfigurationMeta fields 1 and 2. Each peer has a one-byte name.
    current = b"".join(b"\x0a\x01" + name.encode() for name in new)
    previous = b"".join(b"\x12\x01" + name.encode() for name in old)
    return record(term, 3, current + previous)


def history(term: int) -> list[bytes]:
    entries = [record(term, 1, b""), record(term, 2, b"Steve")]
    voters = "a"
    for peer in "bcde":
        entries.append(configuration(term, voters + peer, voters))
        voters += peer
        entries.append(configuration(term, voters))

    entries.append(record(term, 2, b"Shirley"))
    while len(voters) > 1:
        entries.append(configuration(term, voters[:-1], voters))
        voters = voters[:-1]
        entries.append(configuration(term, voters))

    return entries


def check_store(root: Path, local: str, entries: list[bytes]) -> int:
    store = root / f"log-{local}" / "quorumkit"
    initial = (
        struct.pack(">I", 1) + sized(b"a")
        if local == "a"
        else struct.pack(">I", 0)
    )
    identity = sized(sized(b"registry") + sized(local.encode()) + initial)
    assert (store / "identity.v1").read_bytes() == identity, local

    # A retiring voter can miss the last entries. It reported Shirley at
    # index 11. Its disk must contain a complete prefix through that edit.
    segment = store / "log" / "log_inprogress_00000000000000000001"
    disk = segment.read_bytes()
    offset = 0
    for index, entry in enumerate(entries, start=1):
        if local != "a" and index > 11 and offset == len(disk):
            return index - 1

        assert disk.startswith(entry, offset), (local, index, offset)
        offset += len(entry)

    assert offset == len(disk), (local, offset, len(disk))
    return len(entries)


def check_snapshot(root: Path, term: int, *, restarted: bool) -> None:
    # The snapshot replaces the first twenty entries, including the
    # opening entry after B's removal. Only A can vote at this cut.
    store = root / "log-a" / "quorumkit"
    position = struct.pack(">QQ", term, 20)
    voters = struct.pack(">I", 1) + sized(b"a") + struct.pack(">I", 0)
    header = b"QKRI\x01" + sized(b"registry") + sized(b"names/1")
    body = header + position + voters + sized(b"SteveShirley")
    image = sized(body + struct.pack(">I", zlib.crc32(body)))
    assert (store / "image").read_bytes() == image

    # LogMeta field one sets the first surviving index to 21. The next
    # election can append a no-op after Gus. It cannot change his entry.
    log = store / "log"
    assert (log / "log_meta").read_bytes() == sized(b"\x08\x15")
    (segment,) = log.glob("log_inprogress_*")
    assert segment.name == "log_inprogress_00000000000000000021"
    suffix = record(term, 2, b"Gus")
    if restarted:
        suffix += record(term + 1, 1, b"")
    assert segment.read_bytes() == suffix


def check_transfer(root: Path, term: int) -> None:
    """Read both disks without using the SDK or building another 64 MiB copy."""
    size = 64 * 1024 * 1024
    header = (
        b"QKRI\x01"
        + sized(b"registry")
        + sized(b"padded/1")
        + struct.pack(">QQI", term, 2, 1)
        + sized(b"a")
        + struct.pack(">II", 0, size)
    )
    prefix = struct.pack(">I", len(header) + size + 4) + header + b"Steve"
    suffix = (
        record(term, 2, b"Shirley")
        + configuration(term, "ab", "a")
        + configuration(term, "ab")
        + record(term, 2, b"Gus")
    )
    for local in ("a", "b"):
        store = root / f"log-{local}" / "quorumkit"
        initial = (
            struct.pack(">I", 1) + sized(b"a") if local == "a" else bytes(4)
        )
        identity = sized(sized(b"registry") + sized(local.encode()) + initial)
        assert (store / "identity.v1").read_bytes() == identity, local

        # A starts at term 1 and elects itself in term 2. B learns the term
        # during catch-up and keeps its own empty vote after installation.
        assert term == 2
        vote = b"a" if local == "a" else b"0.0.0.0:0:0"
        hard_state = sized(b"\x08\x02\x12" + bytes([len(vote)]) + vote)
        assert (store / "raft_meta/raft_meta").read_bytes() == hard_state, local

        # The first four bytes count the record. The checksum covers the
        # following bytes through the last zero of the application image.
        with (store / "image").open("rb") as image:
            assert image.read(len(prefix)) == prefix, local
            checksum = zlib.crc32(prefix[4:])
            left = size - 5
            while left:
                block = image.read(min(left, 1024 * 1024))
                assert block and block.count(b"\0") == len(block), (local, left)
                checksum = zlib.crc32(block, checksum)
                left -= len(block)
            assert image.read(5) == struct.pack(">I", checksum), local

        log = store / "log"
        assert (log / "log_meta").read_bytes() == sized(b"\x08\x03"), local
        (segment,) = log.glob("log_inprogress_*")
        assert segment.name == "log_inprogress_00000000000000000003", local
        assert segment.read_bytes() == suffix, local


def recovery_store(
    root: Path,
    local: str,
    term: int,
    index: int,
    roster: str,
    book: bytes,
    *,
    seed: str = "restore",
) -> Path:
    """Read the seed and both learners without using any binding."""
    disk = root / (f"{seed}/seed" if local == "a" else f"log-{local}")
    store = disk / "quorumkit"
    initial = struct.pack(">I", 1) + sized(b"a") if local == "a" else bytes(4)
    identity = sized(b"fees-east") + sized(local.encode()) + initial
    assert (store / "identity.v1").read_bytes() == sized(identity)

    body = b"QKRI\x01" + sized(b"fees-east") + sized(b"receipts/1")
    body += struct.pack(">QQI", term, index, len(roster))
    body += b"".join(sized(name.encode()) for name in roster)
    body += bytes(4) + sized(book)
    assert (store / "image").read_bytes() == sized(
        body + struct.pack(">I", zlib.crc32(body))
    )
    # All positions in the drill fit in a one-byte protobuf varint.
    assert index + 1 < 128
    assert (store / "log/log_meta").read_bytes() == sized(bytes([8, index + 1]))
    return store


def check_import(root: Path, *, joined: bool = False) -> None:
    """Only A has a bootstrap voter. Both learners get A's exact image."""
    original = bytes([2, 41, 7, 7, 42, 2, 9])
    term = 3 if joined else 2
    for local in "abc" if joined else "a":
        store = recovery_store(root, local, 2, 1, "a", original)
        vote = b"a" if local == "a" else b"0.0.0.0:0:0"
        hard = bytes([8, term, 18, len(vote)]) + vote
        assert (store / "raft_meta/raft_meta").read_bytes() == sized(hard)
        segments = list((store / "log").glob("log_inprogress_*"))
        if not joined:
            assert not segments
            continue

        # The first opening after restore commits at 2. Neither install
        # adds a vote. Each learner needs its own joint and final entry.
        suffix = record(3, 1, b"")
        suffix += configuration(3, "ab", "a") + configuration(3, "ab")
        suffix += configuration(3, "abc", "ab") + configuration(3, "abc")
        (segment,) = segments
        assert segment.name == "log_inprogress_00000000000000000002"
        assert segment.read_bytes() == suffix


def check_recovered(root: Path, term: int, index: int, book: bytes) -> None:
    """All three snapshots include the retry, with the total still 10."""
    for local in "abc":
        store = recovery_store(root, local, term, index, "abc", book)
        assert not list((store / "log").glob("log_inprogress_*"))


def check_removals(saved: dict[str, int]) -> None:
    # During removal the joint entry needs both majorities. The final
    # entry needs a majority of the new voters alone (Raft §6).
    before = "abcde"
    for index in (12, 14, 16, 18):
        after = before[:-1]
        for voters in (before, after):
            copies = sum(saved[peer] >= index for peer in voters)
            assert copies > len(voters) // 2, (index, voters, saved)

        copies = sum(saved[peer] >= index + 1 for peer in after)
        assert copies > len(after) // 2, (index + 1, after, saved)
        before = after
