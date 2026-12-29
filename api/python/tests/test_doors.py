"""Can Alice still get her first result after Bob changes the sign?"""

import concurrent.futures
import copy
from typing import Literal

import pytest
from invalid import rejects

from quorumkit import abd


def sign(
    peers: int = 3, writer: int | Literal["all"] = 0, seed: int = 42
) -> abd.Simulation[str]:
    return abd.Simulation(
        initial="Gale", values=abd.UTF8, peers=peers, writer=writer, seed=seed
    )


def test_lost_receipt_and_two_majorities() -> None:
    with sign() as boards:
        alice, bob, carol = boards.doors
        bob.crash()
        carol.crash()

        with pytest.raises(abd.WriteUnknownError) as lost:
            alice.write("Steve", timeout_ms=100)
        with pytest.raises(abd.BusyError):
            alice.write("Shirley")

        alice.crash()
        alice.restart()
        with pytest.raises(ValueError):
            lost.value.pending.wait()
        bob.restart()
        with pytest.raises(PermissionError):
            bob.write("Shirley")
        assert bob.read() == "Steve"

        alice.crash()
        carol.restart()
        assert carol.read() == "Steve"


def test_wait_again_for_the_same_receipt() -> None:
    with sign() as boards:
        alice, bob, carol = boards.doors
        bob.crash()
        carol.crash()
        with pytest.raises(abd.WriteUnknownError) as lost:
            alice.write("Steve", timeout_ms=100)

        first = lost.value.pending
        bob.restart()
        with pytest.raises(abd.WriteUnknownError) as late:
            first.wait(timeout_ms=1)
        assert late.value.pending is first
        receipt = first.wait()
        assert receipt == abd.WriteReceipt(abd.Request(0, 1), abd.Tag(1, 0))
        assert first.wait() == receipt
        assert bob.read() == "Steve"

        alice.crash()
        alice.restart()
        second = alice.write("Shirley")
        assert second.request == abd.Request(0, 2)
        assert second.tag == abd.Tag(2, 0)
        with pytest.raises(ValueError):
            first.wait()


def test_even_group_waits_for_a_third_door() -> None:
    with sign(4, writer=3) as boards:
        a, b, c, _ = boards.doors
        a.crash()
        b.crash()
        with pytest.raises(abd.ReadTimeoutError) as late:
            c.read(timeout_ms=100)
        with pytest.raises(abd.BusyError):
            c.begin_read()

        b.restart()
        read = late.value.pending
        result = read.wait()
        assert result == abd.ReadResult(abd.Request(2, 1), abd.INITIAL, "Gale")
        assert c.read() == "Gale"
        with pytest.raises(ValueError):
            read.wait()


def test_two_writers_repeat_the_c_race() -> None:
    for seed, a, b, name in (
        (0, 2, 1, "Steve"),
        (1, 1, 1, "Shirley"),
        (6, 1, 2, "Shirley"),
    ):
        with sign(writer="all", seed=seed) as boards:
            alice, bob, carol = boards.doors
            left = alice.begin_write("Steve")
            right = bob.begin_write("Shirley")
            assert left.wait().tag == abd.Tag(a, 0)
            assert right.wait().tag == abd.Tag(b, 1)
            result = carol.read_with_tag()
            assert result.value == name
            winner = abd.Tag(a, 0) if a > b else abd.Tag(b, 1)
            assert result.tag == winner


def test_one_millisecond_receipt_arrives_during_another_call() -> None:
    with sign() as boards:
        alice, bob, _ = boards.doors
        with pytest.raises(abd.WriteUnknownError) as lost:
            alice.write("Steve", timeout_ms=1)

        bob.read()
        assert lost.value.pending.wait().tag == abd.Tag(1, 0)
        assert bob.read() == "Steve"


@pytest.mark.parametrize(
    "value", [bytearray(b"\0\xff" * 32_768), "Gale"], ids=["mutable", "text"]
)
def test_bytes_codec_rejects_other_types(value: object) -> None:
    with abd.Simulation(
        initial=b"", values=abd.BYTES, peers=64, writer=63
    ) as boards:
        rejects("Encode the value as bytes", boards.doors[63].write, value)
        assert boards.doors[63].write(b"Gale").tag == abd.Tag(1, 63)


def test_bytes_and_limits() -> None:
    full = b"\0\xff" * 32_768
    with abd.Simulation(
        initial=b"", values=abd.BYTES, peers=64, writer=63
    ) as boards:
        last = boards.doors[63]
        with pytest.raises(ValueError):
            last.write(full + b"x")
        assert last.write(full).tag == abd.Tag(1, 63)
        assert boards.doors[0].read() == full

    with abd.Simulation(
        initial=full, values=abd.BYTES, peers=1, writer="all"
    ) as boards:
        (door,) = boards.doors
        door.write(b"")
        assert door.read() == b""


def test_codec_owns_read_values() -> None:
    values = abd.Codec(bytes, bytearray)
    initial = bytearray(b"Gale")
    with abd.Simulation(
        initial=initial, values=values, peers=1, writer=0
    ) as boards:
        (door,) = boards.doors
        initial.clear()
        assert door.read() == b"Gale"

        name = bytearray(b"Steve")
        write = door.begin_write(name)
        name.clear()
        write.wait()
        read = door.begin_read()
        read.wait().value.clear()
        assert read.wait().value == b"Steve"


def test_encoding_precedes_admission() -> None:
    with abd.Simulation(
        initial=0, values=abd.INT64, writer=0, peers=1
    ) as boards:
        (door,) = boards.doors
        with pytest.raises(OverflowError):
            door.write(1 << 63)
        with pytest.raises(TypeError):
            door.write(False)
        for ms in (0, 60_001):
            with pytest.raises(ValueError):
                door.write(7, timeout_ms=ms)
            with pytest.raises(ValueError):
                door.read(timeout_ms=ms)
            with pytest.raises(ValueError):
                door.read_with_tag(timeout_ms=ms)

        receipt = door.write(-1, timeout_ms=1)
        assert receipt.request.sequence == 1
        assert door.read() == -1


def test_reentry_and_failed_decoding() -> None:
    def decode(data: bytes) -> str:
        with pytest.raises(RuntimeError):
            door.crash()
        with pytest.raises(RuntimeError):
            boards.close()
        if data == b"error":
            raise ArithmeticError("bad display")
        return data.decode()

    with abd.Simulation(
        initial="Gale", values=abd.Codec(str.encode, decode), writer=0
    ) as boards:
        door = boards.doors[0]
        door.write("error")
        with pytest.raises(ArithmeticError):
            door.read()
        door.write("Steve\0🌕")
        assert door.read() == "Steve\x00🌕"


def test_owner_and_independent_disks() -> None:
    with sign(1) as left, sign(1) as right:
        (alice,) = left.doors
        (bob,) = right.doors
        alice.write("Steve")
        assert bob.read() == "Gale"
        with pytest.raises(TypeError):
            copy.copy(left)
        with pytest.raises(TypeError):
            copy.deepcopy(alice)
        with pytest.raises(RuntimeError):
            left.__enter__()

        with concurrent.futures.ThreadPoolExecutor(1) as pool:
            with pytest.raises(RuntimeError):
                pool.submit(alice.read).result()
            with pytest.raises(RuntimeError):
                pool.submit(left.close).result()

        left.close()
        with pytest.raises(RuntimeError):
            alice.read()
        bob.write("Shirley")
        assert bob.read() == "Shirley"

    with pytest.raises(RuntimeError):
        right.__enter__()
    with pytest.raises(RuntimeError):
        bob.restart()


def test_reject_bad_inputs_before_ctypes_conversion() -> None:
    for invalid in ("0", None):
        rejects("Choose a writer", sign, writer=invalid)

    for writer in (True, 3, -1, (1 << 64) - 1, 1 << 64):
        with pytest.raises((TypeError, ValueError, OverflowError)):
            sign(writer=writer)
    for size in (0, 65, 1 << 64, True):
        with pytest.raises((TypeError, ValueError, OverflowError)):
            sign(size)
    with pytest.raises(OverflowError):
        sign(seed=-1)

    with sign(seed=(1 << 64) - 1) as boards:
        alice = boards.doors[0]
        with pytest.raises(ValueError):
            alice.restart()
        alice.crash()
        with pytest.raises(ValueError):
            alice.crash()
        with pytest.raises(ValueError):
            alice.read()
        alice.restart()
        with pytest.raises(TypeError):
            alice.read(timeout_ms=True)
        with pytest.raises(OverflowError):
            alice.read(timeout_ms=1 << 64)
        assert alice.read(timeout_ms=60000) == "Gale"
