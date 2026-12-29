"""Can B close before A opens the reply? The packet belongs to its step."""

import copy
import itertools
import struct
from concurrent.futures import ThreadPoolExecutor
from dataclasses import FrozenInstanceError, replace

import pytest
from quorumkit._native import library
from quorumkit.swim import Health, Outcome, Report, Timer, TimerKind, View

from quorumkit import swim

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


@pytest.mark.skipif(ENABLED, reason="SDK includes SWIM")
def test_default_sdk_has_no_detector():
    for _ in range(2):
        with pytest.raises(RuntimeError, match="QUORUMKIT_BUILD_SWIM=ON"):
            desk()


@pytest.mark.skipif(not ENABLED, reason="SDK has no detector")
class TestDetector:
    def packet(self, step, to):
        (packet,) = step.outgoing
        assert packet.to == to
        assert type(packet.data) is bytes
        return packet.data

    def test_helper_zero_answers_before_the_direct_ack(self):
        with desk() as a, desk(3, [A, B], boot=8) as c:
            helpers = [0]
            ping = a.probe(10, 3, helpers)
            helpers.clear()
            timer = Timer(TimerKind.ASK, 1, 3, 7, 1, 0, 13)
            assert ping.timers == (timer,)
            direct = c.receive(11, 1, self.packet(ping, 3))

            with desk(0, [A, C], boot=9) as b:
                ask = a.timeout(13, timer)
                deadline = Timer(TimerKind.DEADLINE, 1, 3, 7, 1, 0, 20)
                assert ask.timers == (deadline,)

                retry = b.receive(14, 1, self.packet(ask, 0))
                ack = c.receive(15, 0, self.packet(retry, 3))
                relay = b.receive(16, 3, self.packet(ack, 0))

            answer = a.receive(17, 0, self.packet(relay, 1))
            assert answer.timers == ()
            assert answer.result == swim.Result(
                Outcome.RELAYED, 1, 3, 7, 1, 0, 10, 20, 17, 0
            )

            second = a.probe(20, 3)
            late = a.receive(21, 3, self.packet(direct, 1))
            assert late.result is None
            assert late.timers == second.timers
            assert a.timeout(31, timer).result is None

            miss = a.timeout(36, second.timers[0])
            assert miss.result == swim.Result(
                Outcome.MISSED, 1, 3, 7, 2, 0, 20, 30, 36, None
            )
            alarm = Timer(TimerKind.EXPIRE, 1, 3, 0, 0, 0, 56)
            assert miss.timers == (alarm,)
            assert miss.changes == (View(1, Report(3, 0, Health.SUSPECT), 36),)

        assert self.packet(ping, 3)[:5] == b"SWIM1"
        assert answer.result.via == 0
        for record, field, value in ((timer, "due", 0), (miss, "changes", ())):
            with pytest.raises(FrozenInstanceError):
                setattr(record, field, value)

    def test_old_answer_brings_a_new_report(self):
        with desk() as a, desk(3, [A, B]) as c:
            suspect = Report(3, 0, Health.SUSPECT)
            alarm = a.notice(0, suspect).timers[0]
            ping = a.probe(0, 3)
            held = c.receive(1, 1, self.packet(ping, 3))
            assert held.incarnation == 1
            assert a.timeout(10, ping.timers[0]).timers == (alarm,)

            second = a.probe(10, 3)
            late = a.receive(11, 3, self.packet(held, 1))
            alive = Report(3, 1, Health.ALIVE)
            assert late.changes == (View(1, alive, 11),)
            assert late.result is None
            assert late.timers == (second.timers[0],)

            # The second probe sampled incarnation 0. See SWIM §4.2.
            end = a.timeout(20, late.timers[0])
            assert end.result.outcome == Outcome.MISSED
            assert end.result.incarnation == 0
            assert (end.changes, end.timers) == ((), ())
            assert a.timeout(20, alarm).changes == ()
            assert a.notice(21, suspect).changes == ()

            left = Report(3, 1, Health.LEFT)
            assert a.notice(22, left).changes == (View(1, left, 22),)
            assert a.notice(23, alive).changes == ()
            with pytest.raises(ValueError):
                a.probe(24, 3)

    def test_only_a_complete_ack_from_c_finishes_the_probe(self):
        with desk(settings=replace(SETTINGS, room=0)) as a:
            suspect = Report(3, 0, Health.SUSPECT)
            alarm = a.notice(9, suspect).timers[0]
            ping = a.probe(10, 3)

            # Read and write SWIM1 independently. The last word names C.
            header = struct.Struct(">5sQBBQQQQQ")
            assert header.unpack(self.packet(ping, 3)) == (
                b"SWIM1",
                1,
                0,
                0,
                3,
                1,
                7,
                1,
                3,
            )
            ack = header.pack(b"SWIM1", 3, 2, 0, 1, 1, 7, 1, 3)
            for size in range(len(ack)):
                with pytest.raises(ValueError):
                    a.receive(99, 3, ack[:size])
                assert a.last_step == ping

            with pytest.raises(ValueError):
                a.receive(99, 0, ack)
            with pytest.raises(ValueError):
                a.receive(99, 3, ack + b"\0")
            with pytest.raises(ValueError):
                a.receive(99, 3, bytes(1144))
            with pytest.raises(TypeError):
                a.receive(99, 3, bytearray(ack))
            with pytest.raises(ValueError):
                a.probe(99, 0)
            assert a.last_step == ping

            answer = a.receive(12, 3, ack)
            assert answer.result == swim.Result(
                Outcome.DIRECT, 1, 3, 7, 1, 0, 10, 20, 12, None
            )
            assert answer.timers == (alarm,)
            dead = Report(3, 0, Health.DEAD)
            assert a.timeout(29, alarm).changes == (View(1, dead, 29),)

    def test_all_timers_and_the_last_report_fit(self):
        rows = [Report(i, MAX - i, Health.SUSPECT) for i in range(512)]
        full = replace(SETTINGS, room=64)
        session = desk(MAX, iter(rows), now=5, boot=MAX, settings=full)
        rows.clear()

        with session as a:
            start = a.last_step
            assert len(start.changes) == 512
            last = Report(511, MAX - 511, Health.SUSPECT)
            assert start.changes[-1] == View(MAX, last, 5)
            assert len(start.timers) == 512
            assert start.timers[0] == Timer(
                TimerKind.EXPIRE, MAX, 0, 0, 0, MAX, 25
            )

            with pytest.raises(ValueError):
                a.timeout(4, start.timers[0])
            with pytest.raises(ValueError):
                a.probe(5, 0, itertools.count(1))
            with pytest.raises(OverflowError):
                a.probe(MAX - 9, 0)
            assert a.last_step == start

            ping = a.probe(6, 0, range(1, 17))
            assert len(ping.timers) == 513
            assert ping.timers[0].boot == MAX
            ask = a.timeout(9, ping.timers[0])
            assert [p.to for p in ask.outgoing] == list(range(1, 17))
            assert [len(p.data) for p in ask.outgoing] == [72] * 2 + [55] * 14

            end = a.timeout(16, ask.timers[0])
            assert end.result.incarnation == MAX
            assert end.timers == start.timers

            for alarm in end.timers[:64]:
                a.timeout(25, alarm)

            packet = self.packet(a.probe(26, 64), 64)
            assert len(packet) == 1143

        peers = [Report(i, 0, Health.ALIVE) for i in (*range(64), MAX)]
        with desk(64, peers, settings=full) as receiver:
            seen = receiver.receive(27, MAX, packet)
            assert len(seen.changes) == 64
            assert seen.changes[-1] == View(
                64, Report(63, MAX - 63, Health.DEAD), 27
            )

    def test_starting_rows_and_settings(self):
        with desk(others=[]) as alone:
            assert alone.last_step.changes == ()
            with pytest.raises(ValueError):
                alone.probe(0, 3)

        with pytest.raises(TypeError):
            desk(settings=None)
        for wrong in ("", b"", [3], [replace(C, state=0)]):
            with pytest.raises(TypeError):
                desk(others=wrong)

        for rows in ([A], [C, C], itertools.repeat(C)):
            with pytest.raises(ValueError), desk(others=rows):
                pytest.fail("Opened an invalid inventory")

        for settings in (
            replace(SETTINGS, wait=0),
            replace(SETTINGS, period=8),
            replace(SETTINGS, grace=0),
            replace(SETTINGS, room=65),
        ):
            session = desk(settings=settings)
            with pytest.raises(ValueError):
                session.__enter__()
            with pytest.raises(RuntimeError):
                session.__enter__()

    def test_bad_inputs_never_wrap(self):
        with desk() as a:
            initial = a.last_step
            for error, bad in (
                (OverflowError, -1),
                (OverflowError, MAX + 1),
                (TypeError, True),
                (TypeError, 1.0),
            ):
                with pytest.raises(error):
                    desk(boot=bad)
                with pytest.raises(error):
                    desk(settings=replace(SETTINGS, copies=bad))
                with pytest.raises(error):
                    a.probe(bad, 3)
                with pytest.raises(error):
                    a.probe(0, bad)
                with pytest.raises(error):
                    a.probe(0, 3, [bad])
                with pytest.raises(error):
                    a.notice(0, replace(C, incarnation=bad))

            with pytest.raises(TypeError):
                a.notice(0, replace(C, state=Outcome.MISSED))
            with pytest.raises(TypeError):
                a.probe(0, 3, b"\0")
            with pytest.raises(ValueError):
                a.probe(0, 3, [0, 0])
            assert a.last_step == initial

    def test_last_tick(self):
        suspect = Report(3, 9, Health.SUSPECT)
        with (
            pytest.raises(OverflowError),
            desk(others=[suspect], now=MAX - 19),
        ):
            pytest.fail("Wrapped the deadline")

        with desk(others=[suspect], now=MAX - 20) as a:
            alarm = a.last_step.timers[0]
            assert alarm.due == MAX
            with pytest.raises(OverflowError):
                a.timeout(MAX, replace(alarm, due=-1))
            with pytest.raises(TypeError):
                a.timeout(MAX, replace(alarm, kind=Health.DEAD))
            with pytest.raises(ValueError):
                a.timeout(MAX, replace(alarm, boot=7))
            assert a.timeout(MAX, alarm).changes[0].report.state == Health.DEAD

    def test_repeat_the_copy_after_an_allocation_failure(self, monkeypatch):
        def fail_copy(*args, **kwargs):
            raise MemoryError

        with desk() as a:
            with monkeypatch.context() as patch:
                patch.setattr(swim, "Packet", fail_copy)
                with pytest.raises(MemoryError):
                    a.probe(10, 3)

            ping = a.last_step
            assert self.packet(ping, 3)[:5] == b"SWIM1"
            assert a.timeout(20, ping.timers[0]).result.sequence == 1

    def test_only_the_opening_thread_can_call_or_close(self):
        with desk() as a, ThreadPoolExecutor(1) as other:
            with pytest.raises(RuntimeError):
                a.__enter__()
            with pytest.raises(TypeError):
                copy.copy(a)
            with pytest.raises(RuntimeError):
                other.submit(a.close).result()
            with pytest.raises(RuntimeError):
                other.submit(a.probe, 0, 3).result()

            def helpers():
                with pytest.raises(RuntimeError):
                    a.close()
                with pytest.raises(RuntimeError):
                    a.probe(0, 3)
                yield 0

            ping = a.probe(0, 3, helpers())
            assert ping.timers[0].sequence == 1

        a.close()
        with pytest.raises(RuntimeError):
            a.probe(1, 3)
        with pytest.raises(RuntimeError):
            _ = a.last_step
        with pytest.raises(RuntimeError):
            a.__enter__()
