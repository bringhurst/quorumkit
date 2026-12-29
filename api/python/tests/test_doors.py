"""Can Alice wait for her first receipt after Bob changes the sign?"""

import concurrent.futures
import copy
import unittest

from quorumkit import abd


def sign(peers=3, writer=0, seed=42):
    return abd.Simulation(
        initial="Gale", values=abd.UTF8, peers=peers, writer=writer, seed=seed
    )


class DoorsTest(unittest.TestCase):
    def test_lost_receipt_and_two_majorities(self):
        with sign() as boards:
            alice, bob, carol = boards.doors
            bob.crash()
            carol.crash()

            with self.assertRaises(abd.WriteUnknownError) as lost:
                alice.write("Steve", timeout_ms=100)
            self.assertRaises(abd.BusyError, alice.write, "Shirley")

            alice.crash()
            alice.restart()
            self.assertRaises(ValueError, lost.exception.pending.wait)
            bob.restart()
            self.assertRaises(PermissionError, bob.write, "Shirley")
            self.assertEqual(bob.read(), "Steve")

            alice.crash()
            carol.restart()
            self.assertEqual(carol.read(), "Steve")

    def test_wait_again_for_the_same_receipt(self):
        with sign() as boards:
            alice, bob, carol = boards.doors
            bob.crash()
            carol.crash()
            with self.assertRaises(abd.WriteUnknownError) as lost:
                alice.write("Steve", timeout_ms=100)

            first = lost.exception.pending
            bob.restart()
            with self.assertRaises(abd.WriteUnknownError) as late:
                first.wait(timeout_ms=1)
            self.assertIs(late.exception.pending, first)
            receipt = first.wait()
            self.assertEqual(
                receipt, abd.WriteReceipt(abd.Request(0, 1), abd.Tag(1, 0))
            )
            self.assertEqual(first.wait(), receipt)
            self.assertEqual(bob.read(), "Steve")

            alice.crash()
            alice.restart()
            second = alice.write("Shirley")
            self.assertEqual(second.request, abd.Request(0, 2))
            self.assertEqual(second.tag, abd.Tag(2, 0))
            self.assertRaises(ValueError, first.wait)

    def test_even_group_waits_for_a_third_door(self):
        with sign(4, writer=3) as boards:
            a, b, c, _ = boards.doors
            a.crash()
            b.crash()
            with self.assertRaises(abd.ReadTimeoutError) as late:
                c.read(timeout_ms=100)
            self.assertRaises(abd.BusyError, c.begin_read)

            b.restart()
            read = late.exception.pending
            result = read.wait()
            self.assertEqual(
                result, abd.ReadResult(abd.Request(2, 1), abd.INITIAL, "Gale")
            )
            self.assertEqual(c.read(), "Gale")
            self.assertRaises(ValueError, read.wait)

    def test_two_writers_repeat_the_c_race(self):
        for seed, a, b, name in (
            (0, 2, 1, "Steve"),
            (1, 1, 1, "Shirley"),
            (6, 1, 2, "Shirley"),
        ):
            with sign(writer="all", seed=seed) as boards:
                alice, bob, carol = boards.doors
                left = alice.begin_write("Steve")
                right = bob.begin_write("Shirley")
                self.assertEqual(left.wait().tag, abd.Tag(a, 0))
                self.assertEqual(right.wait().tag, abd.Tag(b, 1))
                result = carol.read_with_tag()
                self.assertEqual(result.value, name)
                winner = abd.Tag(a, 0) if a > b else abd.Tag(b, 1)
                self.assertEqual(result.tag, winner)

    def test_one_millisecond_receipt_arrives_during_another_call(self):
        with sign() as boards:
            alice, bob, _ = boards.doors
            with self.assertRaises(abd.WriteUnknownError) as lost:
                alice.write("Steve", timeout_ms=1)

            bob.read()
            self.assertEqual(lost.exception.pending.wait().tag, abd.Tag(1, 0))
            self.assertEqual(bob.read(), "Steve")

    def test_bytes_and_limits(self):
        full = b"\0\xff" * 32_768
        with abd.Simulation(
            initial=b"", values=abd.BYTES, peers=64, writer=63
        ) as boards:
            last = boards.doors[63]
            self.assertRaises(TypeError, last.write, bytearray(full))
            self.assertRaises(ValueError, last.write, full + b"x")
            self.assertEqual(last.write(full).tag, abd.Tag(1, 63))
            self.assertEqual(boards.doors[0].read(), full)

        with abd.Simulation(
            initial=full, values=abd.BYTES, peers=1, writer="all"
        ) as boards:
            (door,) = boards.doors
            door.write(b"")
            self.assertEqual(door.read(), b"")

    def test_codec_owns_read_values(self):
        values = abd.Codec(bytes, bytearray)
        initial = bytearray(b"Gale")
        with abd.Simulation(
            initial=initial, values=values, peers=1, writer=0
        ) as boards:
            (door,) = boards.doors
            initial.clear()
            self.assertEqual(door.read(), b"Gale")

            name = bytearray(b"Steve")
            write = door.begin_write(name)
            name.clear()
            write.wait()
            read = door.begin_read()
            read.wait().value.clear()
            self.assertEqual(read.wait().value, b"Steve")

    def test_encoding_precedes_admission(self):
        with abd.Simulation(
            initial=0, values=abd.INT64, writer=0, peers=1
        ) as boards:
            (door,) = boards.doors
            self.assertRaises(OverflowError, door.write, 1 << 63)
            self.assertRaises(TypeError, door.write, False)
            for ms in (0, 60_001):
                self.assertRaises(ValueError, door.write, 7, timeout_ms=ms)
                self.assertRaises(ValueError, door.read, timeout_ms=ms)
                self.assertRaises(ValueError, door.read_with_tag, timeout_ms=ms)

            receipt = door.write(-1, timeout_ms=1)
            self.assertEqual(receipt.request.sequence, 1)
            self.assertEqual(door.read(), -1)

    def test_reentry_and_failed_decoding(self):
        def decode(data):
            self.assertRaises(RuntimeError, door.crash)
            self.assertRaises(RuntimeError, boards.close)
            if data == b"error":
                raise ArithmeticError("bad display")
            return data.decode()

        with abd.Simulation(
            initial="Gale", values=abd.Codec(str.encode, decode), writer=0
        ) as boards:
            door = boards.doors[0]
            door.write("error")
            self.assertRaises(ArithmeticError, door.read)
            door.write("Steve\0🌕")
            self.assertEqual(door.read(), "Steve\0🌕")

    def test_owner_and_independent_disks(self):
        with sign(1) as left, sign(1) as right:
            (alice,) = left.doors
            (bob,) = right.doors
            alice.write("Steve")
            self.assertEqual(bob.read(), "Gale")
            self.assertRaises(TypeError, copy.copy, left)
            self.assertRaises(TypeError, copy.deepcopy, alice)
            self.assertRaises(RuntimeError, left.__enter__)

            with concurrent.futures.ThreadPoolExecutor(1) as pool:
                self.assertRaises(RuntimeError, pool.submit(alice.read).result)
                self.assertRaises(RuntimeError, pool.submit(left.close).result)

            left.close()
            self.assertRaises(RuntimeError, alice.read)
            bob.write("Shirley")
            self.assertEqual(bob.read(), "Shirley")

        self.assertRaises(RuntimeError, right.__enter__)
        self.assertRaises(RuntimeError, bob.restart)

    def test_reject_bad_inputs_before_ctypes_conversion(self):
        for writer in ("0", True, None, 3, -1, (1 << 64) - 1, 1 << 64):
            self.assertRaises(
                (TypeError, ValueError, OverflowError), sign, writer=writer
            )
        for size in (0, 65, 1 << 64, True):
            self.assertRaises(
                (TypeError, ValueError, OverflowError), sign, size
            )
        self.assertRaises(OverflowError, sign, seed=-1)

        with sign(seed=(1 << 64) - 1) as boards:
            alice = boards.doors[0]
            self.assertRaises(ValueError, alice.restart)
            alice.crash()
            self.assertRaises(ValueError, alice.crash)
            self.assertRaises(ValueError, alice.read)
            alice.restart()
            self.assertRaises(TypeError, alice.read, timeout_ms=True)
            self.assertRaises(OverflowError, alice.read, timeout_ms=1 << 64)
            self.assertEqual(alice.read(timeout_ms=60_000), "Gale")
