"""Can B close before A opens the reply? The packet belongs to its step."""

import copy
import itertools
import struct
import unittest
from concurrent.futures import ThreadPoolExecutor
from dataclasses import FrozenInstanceError, replace
from unittest.mock import patch

from quorumkit import swim
from quorumkit._native import library
from quorumkit.swim import Health, Outcome, Report, Timer, TimerKind, View

ENABLED = hasattr(library, "quorumkit_swim_open")
MAX = (1 << 64) - 1
SETTINGS = swim.Settings(wait=3, period=10, grace=20, copies=3, room=2)
A = Report(1, 0, Health.ALIVE)
B = Report(0, 0, Health.ALIVE)
C = Report(3, 0, Health.ALIVE)


def desk(node=1, others=(B, C), *, now=0, boot=7, settings=SETTINGS):
    return swim.Detector(
        node, boot=boot, now=now, others=others, settings=settings
    )


@unittest.skipIf(ENABLED, "SDK includes SWIM")
class DefaultTest(unittest.TestCase):
    def test_default_sdk_has_no_detector(self):
        for _ in range(2):
            with self.assertRaisesRegex(
                RuntimeError, "QUORUMKIT_BUILD_SWIM=ON"
            ):
                desk()


@unittest.skipUnless(ENABLED, "SDK has no detector")
class DetectorTest(unittest.TestCase):
    def packet(self, step, to):
        (packet,) = step.outgoing
        self.assertEqual(packet.to, to)
        self.assertIs(type(packet.data), bytes)
        return packet.data

    def test_helper_zero_answers_before_the_direct_ack(self):
        with desk() as a, desk(3, [A, B], boot=8) as c:
            helpers = [0]
            ping = a.probe(10, 3, helpers)
            helpers.clear()
            timer = Timer(TimerKind.ASK, 1, 3, 7, 1, 0, 13)
            self.assertEqual(ping.timers, (timer,))
            direct = c.receive(11, 1, self.packet(ping, 3))

            with desk(0, [A, C], boot=9) as b:
                ask = a.timeout(13, timer)
                deadline = Timer(TimerKind.DEADLINE, 1, 3, 7, 1, 0, 20)
                self.assertEqual(ask.timers, (deadline,))

                retry = b.receive(14, 1, self.packet(ask, 0))
                ack = c.receive(15, 0, self.packet(retry, 3))
                relay = b.receive(16, 3, self.packet(ack, 0))

            answer = a.receive(17, 0, self.packet(relay, 1))
            self.assertEqual(answer.timers, ())
            self.assertEqual(
                answer.result,
                swim.Result(Outcome.RELAYED, 1, 3, 7, 1, 0, 10, 20, 17, 0),
            )

            second = a.probe(20, 3)
            late = a.receive(21, 3, self.packet(direct, 1))
            self.assertIsNone(late.result)
            self.assertEqual(late.timers, second.timers)
            self.assertIsNone(a.timeout(31, timer).result)

            miss = a.timeout(36, second.timers[0])
            self.assertEqual(
                miss.result,
                swim.Result(Outcome.MISSED, 1, 3, 7, 2, 0, 20, 30, 36, None),
            )
            alarm = Timer(TimerKind.EXPIRE, 1, 3, 0, 0, 0, 56)
            self.assertEqual(miss.timers, (alarm,))
            self.assertEqual(
                miss.changes, (View(1, Report(3, 0, Health.SUSPECT), 36),)
            )

        self.assertEqual(self.packet(ping, 3)[:5], b"SWIM1")
        self.assertEqual(answer.result.via, 0)
        self.assertRaises(FrozenInstanceError, setattr, timer, "due", 0)
        self.assertRaises(FrozenInstanceError, setattr, miss, "changes", ())

    def test_old_answer_brings_a_new_report(self):
        with desk() as a, desk(3, [A, B]) as c:
            suspect = Report(3, 0, Health.SUSPECT)
            alarm = a.notice(0, suspect).timers[0]
            ping = a.probe(0, 3)
            held = c.receive(1, 1, self.packet(ping, 3))
            self.assertEqual(held.incarnation, 1)
            self.assertEqual(a.timeout(10, ping.timers[0]).timers, (alarm,))

            second = a.probe(10, 3)
            late = a.receive(11, 3, self.packet(held, 1))
            alive = Report(3, 1, Health.ALIVE)
            self.assertEqual(late.changes, (View(1, alive, 11),))
            self.assertIsNone(late.result)
            self.assertEqual(late.timers, (second.timers[0],))

            # The second probe sampled incarnation 0. See SWIM §4.2.
            end = a.timeout(20, late.timers[0])
            self.assertEqual(end.result.outcome, Outcome.MISSED)
            self.assertEqual(end.result.incarnation, 0)
            self.assertEqual((end.changes, end.timers), ((), ()))
            self.assertEqual(a.timeout(20, alarm).changes, ())
            self.assertEqual(a.notice(21, suspect).changes, ())

            left = Report(3, 1, Health.LEFT)
            self.assertEqual(a.notice(22, left).changes, (View(1, left, 22),))
            self.assertEqual(a.notice(23, alive).changes, ())
            self.assertRaises(ValueError, a.probe, 24, 3)

    def test_only_a_complete_ack_from_c_finishes_the_probe(self):
        with desk(settings=replace(SETTINGS, room=0)) as a:
            suspect = Report(3, 0, Health.SUSPECT)
            alarm = a.notice(9, suspect).timers[0]
            ping = a.probe(10, 3)

            # Read and write SWIM1 independently. The last word names C.
            header = struct.Struct(">5sQBBQQQQQ")
            self.assertEqual(
                header.unpack(self.packet(ping, 3)),
                (b"SWIM1", 1, 0, 0, 3, 1, 7, 1, 3),
            )
            ack = header.pack(b"SWIM1", 3, 2, 0, 1, 1, 7, 1, 3)
            for size in range(len(ack)):
                self.assertRaises(ValueError, a.receive, 99, 3, ack[:size])
                self.assertEqual(a.last_step, ping)

            self.assertRaises(ValueError, a.receive, 99, 0, ack)
            self.assertRaises(ValueError, a.receive, 99, 3, ack + b"\0")
            self.assertRaises(ValueError, a.receive, 99, 3, bytes(1144))
            self.assertRaises(TypeError, a.receive, 99, 3, bytearray(ack))
            self.assertRaises(ValueError, a.probe, 99, 0)
            self.assertEqual(a.last_step, ping)

            answer = a.receive(12, 3, ack)
            self.assertEqual(
                answer.result,
                swim.Result(Outcome.DIRECT, 1, 3, 7, 1, 0, 10, 20, 12, None),
            )
            self.assertEqual(answer.timers, (alarm,))
            dead = Report(3, 0, Health.DEAD)
            self.assertEqual(a.timeout(29, alarm).changes, (View(1, dead, 29),))

    def test_all_timers_and_the_last_report_fit(self):
        rows = [Report(i, MAX - i, Health.SUSPECT) for i in range(512)]
        full = replace(SETTINGS, room=64)
        session = desk(MAX, iter(rows), now=5, boot=MAX, settings=full)
        rows.clear()

        with session as a:
            start = a.last_step
            self.assertEqual(len(start.changes), 512)
            last = Report(511, MAX - 511, Health.SUSPECT)
            self.assertEqual(start.changes[-1], View(MAX, last, 5))
            self.assertEqual(len(start.timers), 512)
            self.assertEqual(
                start.timers[0], Timer(TimerKind.EXPIRE, MAX, 0, 0, 0, MAX, 25)
            )

            self.assertRaises(ValueError, a.timeout, 4, start.timers[0])
            self.assertRaises(ValueError, a.probe, 5, 0, itertools.count(1))
            self.assertRaises(OverflowError, a.probe, MAX - 9, 0)
            self.assertEqual(a.last_step, start)

            ping = a.probe(6, 0, range(1, 17))
            self.assertEqual(len(ping.timers), 513)
            self.assertEqual(ping.timers[0].boot, MAX)
            ask = a.timeout(9, ping.timers[0])
            self.assertEqual([p.to for p in ask.outgoing], list(range(1, 17)))
            self.assertEqual(
                [len(p.data) for p in ask.outgoing], [72] * 2 + [55] * 14
            )

            end = a.timeout(16, ask.timers[0])
            self.assertEqual(end.result.incarnation, MAX)
            self.assertEqual(end.timers, start.timers)

            for alarm in end.timers[:64]:
                a.timeout(25, alarm)

            packet = self.packet(a.probe(26, 64), 64)
            self.assertEqual(len(packet), 1143)

        peers = [Report(i, 0, Health.ALIVE) for i in (*range(64), MAX)]
        with desk(64, peers, settings=full) as receiver:
            seen = receiver.receive(27, MAX, packet)
            self.assertEqual(len(seen.changes), 64)
            self.assertEqual(
                seen.changes[-1],
                View(64, Report(63, MAX - 63, Health.DEAD), 27),
            )

    def test_starting_rows_and_settings(self):
        with desk(others=[]) as alone:
            self.assertEqual(alone.last_step.changes, ())
            self.assertRaises(ValueError, alone.probe, 0, 3)

        self.assertRaises(TypeError, desk, settings=None)
        for wrong in ("", b"", [3], [replace(C, state=0)]):
            self.assertRaises(TypeError, desk, others=wrong)

        for rows in ([A], [C, C], itertools.repeat(C)):
            with self.assertRaises(ValueError), desk(others=rows):
                self.fail("Opened an invalid inventory")

        for settings in (
            replace(SETTINGS, wait=0),
            replace(SETTINGS, period=8),
            replace(SETTINGS, grace=0),
            replace(SETTINGS, room=65),
        ):
            session = desk(settings=settings)
            self.assertRaises(ValueError, session.__enter__)
            self.assertRaises(RuntimeError, session.__enter__)

    def test_bad_inputs_never_wrap(self):
        with desk() as a:
            initial = a.last_step
            for error, bad in (
                (OverflowError, -1),
                (OverflowError, MAX + 1),
                (TypeError, True),
                (TypeError, 1.0),
            ):
                self.assertRaises(error, desk, boot=bad)
                self.assertRaises(
                    error, desk, settings=replace(SETTINGS, copies=bad)
                )
                self.assertRaises(error, a.probe, bad, 3)
                self.assertRaises(error, a.probe, 0, bad)
                self.assertRaises(error, a.probe, 0, 3, [bad])
                self.assertRaises(
                    error, a.notice, 0, replace(C, incarnation=bad)
                )

            self.assertRaises(
                TypeError, a.notice, 0, replace(C, state=Outcome.MISSED)
            )
            self.assertRaises(TypeError, a.probe, 0, 3, b"\0")
            self.assertRaises(ValueError, a.probe, 0, 3, [0, 0])
            self.assertEqual(a.last_step, initial)

    def test_last_tick(self):
        suspect = Report(3, 9, Health.SUSPECT)
        with (
            self.assertRaises(OverflowError),
            desk(others=[suspect], now=MAX - 19),
        ):
            self.fail("Wrapped the deadline")

        with desk(others=[suspect], now=MAX - 20) as a:
            alarm = a.last_step.timers[0]
            self.assertEqual(alarm.due, MAX)
            self.assertRaises(
                OverflowError, a.timeout, MAX, replace(alarm, due=-1)
            )
            self.assertRaises(
                TypeError, a.timeout, MAX, replace(alarm, kind=Health.DEAD)
            )
            self.assertRaises(
                ValueError, a.timeout, MAX, replace(alarm, boot=7)
            )
            self.assertEqual(
                a.timeout(MAX, alarm).changes[0].report.state, Health.DEAD
            )

    def test_repeat_the_copy_after_an_allocation_failure(self):
        with desk() as a:
            with patch.object(swim, "Packet", side_effect=MemoryError):
                self.assertRaises(MemoryError, a.probe, 10, 3)

            ping = a.last_step
            self.assertEqual(self.packet(ping, 3)[:5], b"SWIM1")
            self.assertEqual(a.timeout(20, ping.timers[0]).result.sequence, 1)

    def test_only_the_opening_thread_can_call_or_close(self):
        with desk() as a, ThreadPoolExecutor(1) as other:
            self.assertRaises(RuntimeError, a.__enter__)
            self.assertRaises(TypeError, copy.copy, a)
            self.assertRaises(RuntimeError, other.submit(a.close).result)
            self.assertRaises(RuntimeError, other.submit(a.probe, 0, 3).result)

            def helpers():
                self.assertRaises(RuntimeError, a.close)
                self.assertRaises(RuntimeError, a.probe, 0, 3)
                yield 0

            ping = a.probe(0, 3, helpers())
            self.assertEqual(ping.timers[0].sequence, 1)

        a.close()
        self.assertRaises(RuntimeError, a.probe, 1, 3)
        self.assertRaises(RuntimeError, getattr, a, "last_step")
        self.assertRaises(RuntimeError, a.__enter__)
