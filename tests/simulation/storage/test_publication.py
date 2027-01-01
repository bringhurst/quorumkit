"""Read the saved frames without using the writer's decoder or index."""

from dataclasses import dataclass, replace
from itertools import product
from pathlib import Path
from struct import Struct

import pytest
from search import run

HEADER = Struct(">QQQQ")


@dataclass(frozen=True, slots=True)
class Record:
    key: int
    log: int
    offset: int
    payload: bytes


@dataclass(frozen=True, slots=True)
class Manifest:
    applied: int
    start: int
    segment: int
    fenced: int
    count: int
    size: int

    def load(self, root: Path) -> list[Record]:
        # Only the published generation can name this file. An older
        # payload may still exist after the log prefix has been removed.
        data = (root / f"{self.applied}.data").read_bytes()
        if len(data) != self.size:
            raise ValueError("wrong file length")

        records = []
        pos = 0
        for _ in range(self.count):
            if len(data) - pos < HEADER.size:
                raise ValueError("short header")

            key, log, offset, size = HEADER.unpack_from(data, pos)
            pos += HEADER.size
            if len(data) - pos < size:
                raise ValueError("short record")

            records.append(Record(key, log, offset, data[pos : pos + size]))
            pos += size

        if pos != len(data):
            raise ValueError("trailing data")

        # Each file includes all results for log 7, newest first. An
        # expired request still occupies its original offset.
        seen = set[int]()
        for offset, record in enumerate(reversed(records)):
            if record.key in seen:
                raise ValueError("duplicate request")
            if (record.log, record.offset) != (7, offset):
                raise ValueError("wrong position")
            seen.add(record.key)
        return records


IMAGES = [
    Manifest(1, 0, 0, 0, 1, 32),
    Manifest(3, 0, 0, 1, 2, 67),
    Manifest(6, 2, 1, 0, 3, 100),
]


@pytest.fixture
def cuts(tmp_path: Path) -> list[str]:
    lines = iter(run("Publication.lean", [], str(tmp_path)))
    for image in IMAGES:
        assert Manifest(*map(int, next(lines).split())) == image
    return list(lines)


def test_restore(tmp_path: Path, cuts: list[str]) -> None:
    lines = iter(cuts)
    history = [
        Record(41, 7, 0, b""),
        Record(42, 7, 1, b"*\x00\xff"),
        Record(43, 7, 2, b"+"),
    ]

    saved: dict[int, list[Record]] = {}
    for image in IMAGES:
        saved[image.applied] = image.load(tmp_path)
        assert saved[image.applied] == history[: image.count][::-1]

    for old, new in ((1, 3), (3, 6)):
        for step, switched in product(range(10), (0, 1)):
            # Rename is action seven. The directory sync is eight. Only
            # action nine can discard slots covered by the new image.
            visible = new if step >= 8 or (step == 7 and switched) else old
            first = (new if step == 9 else old) + 1
            cut, choice, slot_id, start, log, offset = map(
                int, next(lines).split()
            )
            assert (cut, choice) == (step, switched)
            assert (slot_id, start) == (visible, first)

            # Rebuild the result table from the file and the two appends
            # after slot one. Slot three is the stop and carries no bytes.
            results = {item.key: item for item in saved[visible]}
            for slot, item in ((2, history[1]), (5, history[2])):
                if slot > visible:
                    assert slot >= first
                    assert item.key not in results
                    results[item.key] = item

            correction = results[42]
            assert correction == history[1]
            assert (log, offset) == (correction.log, correction.offset)

    assert list(lines) == []


@pytest.mark.usefixtures("cuts")
@pytest.mark.parametrize(
    ("field", "value", "error"),
    [
        (0, 42, "duplicate request"),
        (8, 8, "wrong position"),
        (16, 1, "wrong position"),
    ],
)
def test_expired_frame(
    tmp_path: Path, field: int, value: int, error: str
) -> None:
    # The oldest record has an empty payload. Change just one word in
    # its header, keeping both manifest counts and the file size intact.
    path = tmp_path / "6.data"
    data = bytearray(path.read_bytes())
    start = len(data) - HEADER.size + field
    data[start : start + 8] = value.to_bytes(8, "big")
    path.write_bytes(data)
    with pytest.raises(ValueError, match=error):
        IMAGES[-1].load(tmp_path)


@pytest.mark.usefixtures("cuts")
def test_missing_result_after_roll(tmp_path: Path) -> None:
    # Drop 42 from the middle of the image after the roll. Both counts
    # still fit the file. Request 43 must keep its original offset two.
    image = IMAGES[-1]
    path = tmp_path / "6.data"
    data = path.read_bytes()
    first = HEADER.size + 1
    last = len(data) - HEADER.size
    assert HEADER.unpack_from(data, first) == (42, 7, 1, 3)
    shortened = data[:first] + data[last:]
    path.write_bytes(shortened)

    with pytest.raises(ValueError, match="wrong position"):
        replace(image, count=2, size=len(shortened)).load(tmp_path)


@pytest.mark.usefixtures("cuts")
def test_incomplete_files(tmp_path: Path) -> None:
    for image in IMAGES:
        path = tmp_path / f"{image.applied}.data"
        data = path.read_bytes()
        with pytest.raises(ValueError, match="trailing data"):
            replace(image, count=image.count - 1).load(tmp_path)
        with pytest.raises(ValueError, match="short header"):
            replace(image, count=image.count + 1).load(tmp_path)

        # A corrupt length can run beyond the file even when both
        # manifest counts match. Give the first frame the whole file.
        path.write_bytes(data[:24] + len(data).to_bytes(8, "big") + data[32:])
        with pytest.raises(ValueError, match="short record"):
            image.load(tmp_path)

        for end in range(len(data)):
            path.write_bytes(data[:end])
            with pytest.raises(ValueError, match="wrong file length"):
                image.load(tmp_path)

        path.unlink()
        with pytest.raises(FileNotFoundError):
            image.load(tmp_path)
        path.write_bytes(data)
