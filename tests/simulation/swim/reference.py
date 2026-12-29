"""When should A first hear about C?

Predict each line from the starting offsets and the link schedule. A probe
on a working link takes 2 ms. A reply through a helper takes 7 ms including
the direct wait. Pause A and even a delivered reply can arrive too late.

Use an event queue with both timeouts queued at probe start. Keep one
ordered pair per row and a list of reports each sender has yet to send.
See SWIM §§3.1 and 4 and the tie rules in the detector guide. For
Lifeguard §IV-A, queue a NACK when the helper gets the request. An ACK
can cancel that event or reach the observer just after it. For §IV-B,
keep each desk's first observation time. Compute the logarithmic delay
from the set of desks that missed the same incarnation. For §IV-C,
start a ping's report list with any suspicion about its destination.
"""

from collections.abc import Callable
from dataclasses import dataclass, field
from functools import partial
from heapq import heappop, heappush
from math import ceil, log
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

    def trace(self) -> str:
        name = ("alive", "suspect", "dead")[self.state]
        return f"{self.subject}:{self.version}:{name}"


class Probe(NamedTuple):
    observer: int
    sequence: int
    subject: int
    helper: int | None
    start: int
    deadline: int
    version: int

    def trace(self) -> str:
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


@dataclass
class Suspicion:
    started: int
    sends: dict[int, int] = field(default_factory=dict)

    def due(self) -> int:
        origins = len(self.sends)
        assert 1 <= origins <= 3
        return self.started + ceil(40 - 20 * log(origins, 3))


class Network:
    def __init__(self, name: str, offsets: list[int], policy: str = "") -> None:
        self.buddy = policy == "buddy"
        self.confirming = policy == "confirm"
        self.suspicions: dict[tuple[int, Report], Suspicion] = {}

        self.paced = policy == "pace"
        self.score = [0] * 4
        self.next_probe = [0] * 4
        self.waiting: set[Probe] = set()
        self.reminders: set[Probe] = set()

        self.crash = name in ("crash", "quiet", "relay", "silent")
        self.cut = name == "cut"
        self.pause = name in ("pause", "crowded")
        self.room = {"quiet": 0, "silent": 0, "crowded": 1}.get(name, 2)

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
            if self.paced:
                self.score[node] = min(self.score[node] + 1, 8)

        self.log(node, "refute" if node == subject else "see", report.trace())
        self.rows[node][subject] = report
        self.news[node].pop(old, None)
        self.news[node][report] = 0

        self.suspicions.pop((node, old), None)
        if report.state == SUSPECT:
            if self.confirming:
                self.suspicions[node, report] = Suspicion(self.now)
            else:
                self.schedule(node, report, self.now + 20)

    def schedule(self, node: int, report: Report, due: int) -> None:
        alarm = partial(self.expire, node, report, due)
        time = self.ready(node, due)
        heappush(self.events, Event(time, (0, node, report.subject + 2), alarm))

    def confirm(self, node: int, claims: dict[Report, int]) -> None:
        # Count an origin once. A refutation retires the old set.
        pending = []
        for report, source in sorted(claims.items()):
            current = self.suspicions.get((node, report))
            if not current or source in current.sends:
                continue

            current.sends[source] = 0
            due = current.due()
            if due <= self.now:
                self.expire(node, report, due)
            else:
                pending.append((report, due))

        for report, due in pending:
            self.log(node, "watch", report.subject, report.version, due)
            self.schedule(node, report, due)

    def expire(self, node: int, report: Report, due: int) -> None:
        if self.rows[node][report.subject] == report:
            if self.confirming and self.suspicions[node, report].due() != due:
                return

            self.log(node, "alarm", report.subject, report.version, due)
            self.learn(node, report._replace(state=DEAD))

    def send(self, src: int, dst: int, kind: str, probe: Probe) -> None:
        # Keep exhausted reports in arrival order. A new origin can
        # give an old subject another turn in the gossip queue.
        counts = self.news[src].copy()
        sources = {}
        for report in counts:
            if self.confirming and report.state == SUSPECT:
                sends = self.suspicions[src, report].sends
                source = min(sends, key=sends.__getitem__)
                sources[report] = source
                counts[report] = sends[source]

        pending = [r for r in counts if counts[r] < 3]
        queue = sorted(pending, key=counts.__getitem__)
        if self.buddy and kind == "ping":
            target = self.rows[src][dst]
            if target.state == SUSPECT:
                if target in queue:
                    queue.remove(target)
                queue.insert(0, target)

        batch = queue[: self.room]
        claims = {}
        for item in batch:
            if item in sources:
                source = sources[item]
                claims[item] = source
                self.suspicions[src, item].sends[source] += 1
            else:
                self.news[src][item] += 1

        self.route(src, dst, kind, probe, batch, claims)

    def nack(self, probe: Probe) -> None:
        if probe in self.reminders:
            assert probe.helper is not None
            self.reminders.remove(probe)
            self.route(probe.helper, probe.observer, "nack", probe, [], {})

    def route(
        self,
        src: int,
        dst: int,
        kind: str,
        probe: Probe,
        batch: list[Report],
        claims: dict[Report, int],
    ) -> None:
        number = self.sent
        self.sent += 1
        lost = (self.crash and dst == 2) or (self.cut and (src, dst) == (2, 0))
        action = "drop" if lost else "send"

        if kind == "nack":
            self.log(src, action, number, dst, kind, probe.trace())
        else:
            raw = packet(src, dst, kind, probe, batch)
            tags = [f"from:{source}" for source in claims.values()]
            reports = [report.trace() for report in batch]
            self.log(
                src,
                action,
                number,
                dst,
                kind,
                probe.trace(),
                *reports,
                *tags,
                raw,
            )

        if lost:
            return

        receive = partial(
            self.receive, number, dst, src, kind, probe, batch, claims
        )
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
        claims: dict[Report, int],
    ) -> None:
        self.log(dst, "receive", number)
        if kind == "nack":
            assert dst == probe.observer and src == probe.helper
            self.waiting.discard(probe)
            return

        if dst == probe.observer and self.active.get(dst) == probe:
            if kind == "ack" and src == probe.subject:
                self.finish(probe, "direct")
            if kind == "forwarded" and src == probe.helper:
                self.finish(probe, f"via:{src}")

        # The owner answers first. Observers publish changes in row order.
        for report in sorted(batch, key=lambda r: (r.subject != dst, r)):
            self.learn(dst, report)

        self.confirm(dst, claims)

        if kind == "ping":
            self.send(dst, src, "ack", probe)
        elif kind == "request":
            self.send(dst, probe.subject, "ping", probe)
            if self.paced:
                # Round 80% of 3 ms up to 3 ticks. Break ties by arrival.
                self.reminders.add(probe)
                time = self.ready(dst, self.now + 3)
                notice = partial(self.nack, probe)
                heappush(self.events, Event(time, (0, dst, 6 + number), notice))

        elif kind == "ack" and dst != probe.observer:
            self.reminders.discard(probe)
            self.send(dst, probe.observer, "forwarded", probe)

    def probe(self, node: int, sample: list[int]) -> None:
        if self.now < self.next_probe[node]:
            return

        eligible = [n for n in sample if self.rows[node][n].state != DEAD]
        if not eligible:
            return

        subject = eligible[0]
        helper = eligible[1] if len(eligible) > 1 else None
        self.sequence[node] += 1
        version = self.rows[node][subject].version

        scale = 1 + self.score[node]
        ask = self.now + 3 * scale
        end = self.now + 10 * scale
        self.next_probe[node] = end

        p = Probe(
            node, self.sequence[node], subject, helper, self.now, end, version
        )
        self.active[node] = p

        self.log(node, "probe", *eligible[:2])
        if self.paced:
            self.log(node, "pace", self.score[node], ask, end)

        self.send(node, subject, "ping", p)

        for phase, due in enumerate((ask, end)):
            timeout = partial(self.timeout, p, due)
            time = self.ready(node, due)
            heappush(self.events, Event(time, (0, node, phase), timeout))

    def timeout(self, p: Probe, due: int) -> None:
        if self.active.get(p.observer) != p:
            return

        self.log(p.observer, "timeout", p.sequence, due)
        if self.now < p.deadline:
            if p.helper is None:
                return

            if self.paced:
                self.waiting.add(p)
            self.send(p.observer, p.helper, "request", p)
        else:
            self.finish(p, "miss")
            rumor = Report(p.subject, p.version, SUSPECT)
            self.learn(p.observer, rumor)
            if self.confirming:
                self.confirm(p.observer, {rumor: p.observer})

    def finish(self, p: Probe, outcome: str) -> None:
        del self.active[p.observer]
        if self.paced:
            change = 1 + int(p in self.waiting) if outcome == "miss" else -1
            self.score[p.observer] = max(
                0, min(8, self.score[p.observer] + change)
            )
            self.waiting.discard(p)

        self.log(
            p.observer,
            "result",
            p.sequence,
            p.subject,
            p.start,
            p.deadline,
            outcome,
        )

    def run(self) -> list[str]:
        while self.events:
            event = heappop(self.events)
            self.now = event.time
            event.run()

        assert not self.active and not self.waiting and not self.reminders
        assert not self.suspicions
        assert self.now <= 120
        return self.trace
