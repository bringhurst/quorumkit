"""When should A first hear about C?

Predict each line from the starting offsets and the link schedule. A probe
on a working link takes 2 ms. A reply through a helper takes 7 ms including
the direct wait. Pause A and even a delivered reply can arrive too late.

Use an event queue with both timeouts booked at probe start. Keep one
ordered pair per row and a list of reports each sender has yet to send.
See SWIM §§3.1 and 4 and the tie rules in the detector guide.
"""

from collections.abc import Callable
from dataclasses import dataclass, field
from functools import partial
from heapq import heappop, heappush
from struct import pack
from typing import NamedTuple

NODES = range(4)
ALIVE, SUSPECT, DEAD = range(3)


@dataclass(order=True)
class Event:
    time: int
    # Timers in desk order, deliveries in send order, then new probes.
    order: tuple[int, int, int]
    run: Callable[[], None] = field(compare=False)


class Report(NamedTuple):
    subject: int
    version: int
    state: int

    def __str__(self) -> str:
        name = ("alive", "suspect", "dead")[self.state]
        return f"{self.subject}:{self.version}:{name}"


class Probe(NamedTuple):
    observer: int
    sequence: int
    subject: int
    helper: int
    start: int
    version: int

    def __str__(self) -> str:
        return f"{self.observer}:1:{self.sequence}:{self.subject}"


def packet(
    src: int, dst: int, kind: str, p: Probe, reports: list[Report]
) -> str:
    tag = ("ping", "request", "ack", "forwarded").index(kind)
    header = b"SWIM1" + pack(">QBBQ", src, tag, len(reports), dst)
    probe = pack(">4Q", p.observer, 1, p.sequence, p.subject)
    news = b"".join(
        pack(">BQQ", r.state, r.subject, r.version) for r in reports
    )
    return (header + probe + news).hex()


class Shop:
    def __init__(self, name: str, offsets: list[int]) -> None:
        self.crash = name in ("crash", "quiet", "relay", "silent")
        self.cut = name == "cut"
        self.pause = name == "pause"
        self.room = 0 if name in ("quiet", "silent") else 2

        self.now = 0
        self.events: list[Event] = []
        self.trace: list[str] = []
        self.sent = 0
        self.active: dict[int, Probe] = {}
        self.sequence = [0] * 4

        self.rows = [[Report(n, 0, ALIVE) for n in NODES] for _ in NODES]
        self.news = [{self.rows[n][n]: 0} for n in NODES]

        for node in NODES:
            if self.crash and node == 2:
                continue

            order = sorted(set(NODES) - {node})
            if name in ("relay", "silent") and node != 0:
                order.remove(2)

            for start in range(0, 120, 10):
                if self.ready(node, start) != start:
                    continue

                first = (offsets[node] + start // 10) % len(order)
                sample = order[first:] + order[:first]
                begin = partial(self.probe, node, sample)
                heappush(self.events, Event(start, (2, node, 0), begin))

    def ready(self, node: int, time: int) -> int:
        if self.pause and node == 0 and 1 <= time < 36:
            return 36
        return time

    def log(self, node: int, *fields: object) -> None:
        self.trace.append(" ".join(map(str, (self.now, node, *fields))))

    def learn(self, node: int, report: Report) -> None:
        subject = report.subject
        old = self.rows[node][subject]
        if report <= old:
            return

        if node == subject:
            assert report.version == old.version and report.state != ALIVE
            report = Report(node, old.version + 1, ALIVE)

        self.log(node, "refute" if node == subject else "see", report)
        self.rows[node][subject] = report
        self.news[node].pop(old, None)
        self.news[node][report] = 0

        if report.state == SUSPECT:
            due = self.now + 20
            alarm = partial(self.expire, node, report, due)
            time = self.ready(node, due)
            heappush(self.events, Event(time, (0, node, subject + 2), alarm))

    def expire(self, node: int, report: Report, due: int) -> None:
        if self.rows[node][report.subject] == report:
            self.log(node, "alarm", report.subject, report.version, due)
            self.learn(node, report._replace(state=DEAD))

    def send(self, src: int, dst: int, kind: str, probe: Probe) -> None:
        pending = self.news[src]
        batch = sorted(pending, key=pending.__getitem__)[: self.room]
        for item in batch:
            pending[item] += 1
            if pending[item] == 3:
                del pending[item]

        number = self.sent
        self.sent += 1
        raw = packet(src, dst, kind, probe, batch)
        if (self.crash and dst == 2) or (self.cut and (src, dst) == (2, 0)):
            self.log(src, "drop", number, dst, kind, probe, *batch, raw)
            return

        self.log(src, "send", number, dst, kind, probe, *batch, raw)
        receive = partial(self.receive, number, dst, src, kind, probe, batch)
        time = self.ready(dst, self.now + 1)
        heappush(self.events, Event(time, (1, number, 0), receive))

    def receive(
        self,
        number: int,
        dst: int,
        src: int,
        kind: str,
        probe: Probe,
        batch: list[Report],
    ) -> None:
        self.log(dst, "receive", number)
        if dst == probe.observer and self.active.get(dst) == probe:
            if kind == "ack" and src == probe.subject:
                self.finish(probe, "direct")
            if kind == "forwarded" and src == probe.helper:
                self.finish(probe, f"via:{src}")

        # The owner answers first. Observers publish changes in row order.
        for report in sorted(batch, key=lambda r: (r.subject != dst, r)):
            self.learn(dst, report)

        if kind == "ping":
            self.send(dst, src, "ack", probe)
        elif kind == "request":
            self.send(dst, probe.subject, "ping", probe)
        elif kind == "ack" and dst != probe.observer:
            self.send(dst, probe.observer, "forwarded", probe)

    def probe(self, node: int, sample: list[int]) -> None:
        eligible = [n for n in sample if self.rows[node][n].state != DEAD]
        subject, helper = eligible[:2]
        self.sequence[node] += 1
        version = self.rows[node][subject].version
        p = Probe(node, self.sequence[node], subject, helper, self.now, version)
        self.active[node] = p

        self.log(node, "probe", subject, helper)
        self.send(node, subject, "ping", p)

        for phase, wait in enumerate((3, 10)):
            due = self.now + wait
            timeout = partial(self.timeout, p, due)
            time = self.ready(node, due)
            heappush(self.events, Event(time, (0, node, phase), timeout))

    def timeout(self, p: Probe, due: int) -> None:
        if self.active.get(p.observer) != p:
            return

        self.log(p.observer, "timeout", p.sequence, due)
        if self.now < p.start + 10:
            self.send(p.observer, p.helper, "request", p)
        else:
            self.finish(p, "miss")
            self.learn(p.observer, Report(p.subject, p.version, SUSPECT))

    def finish(self, p: Probe, outcome: str) -> None:
        del self.active[p.observer]
        self.log(
            p.observer,
            "result",
            p.sequence,
            p.subject,
            p.start,
            p.start + 10,
            outcome,
        )

    def run(self) -> list[str]:
        while self.events:
            event = heappop(self.events)
            self.now = event.time
            event.run()

        assert not self.active
        return self.trace
