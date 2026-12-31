"""Replay one district recording. No voter, model or network participates.

Lean checks the log, append results and grants in the original events.
Here we check the district's journal links, disk copies and reservation book.
Start with empty disks, an empty allocator and one journal per group.
"""

import subprocess
import sys
from collections.abc import Callable, Iterable, Iterator
from dataclasses import asdict, dataclass, field
from pathlib import Path

from assignments import Conflict, Directory, Missing, Owner

ROOT = Path(__file__).resolve().parents[3]
CHECKER = ROOT / "lean/examples/history_checks/Recordings.lean"


@dataclass(frozen=True)
class Event:
    tick: int
    kind: str
    fields: list[str]


def recording(path: Path) -> tuple[str, list[Event]]:
    header, *lines = path.read_text(encoding="utf-8").splitlines()
    version, host, view = header.split()
    if version != "registry2" or host not in ("model", "native", "java"):
        raise ValueError("unknown format")
    if view not in ("operator", "caller"):
        raise ValueError("unknown view")

    events: list[Event] = []
    for line in lines:
        tick, kind, *fields = line.split()
        if not tick.isdecimal() or events and int(tick) <= events[-1].tick:
            raise ValueError("out of sequence")
        expected = events[-1].tick + 1 if events else 1
        if view == "operator" and int(tick) > expected:
            events.append(Event(expected, "gap", ["source"]))
        events.append(Event(int(tick), kind, fields))

    if not events or events[-1].kind != "end":
        raise ValueError("truncated recording")
    return header, events


@dataclass(frozen=True)
class Charge:
    request: str
    key: str
    name: str
    log: str
    offset: str

    def encode(self) -> bytes:
        fields = (self.request, self.key, self.name, self.log, self.offset)
        return " ".join(fields).encode()


def charges(fields: list[str]) -> list[Charge]:
    result = []
    for record in " ".join(fields).split(","):
        parts = record.split()
        if len(parts) != 5:
            raise ValueError("bad request image")

        result.append(Charge(*parts))

    return result


@dataclass(frozen=True)
class Assignment:
    generation: str
    number: str
    start: str
    writer: str
    copies: str


@dataclass
class Requests:
    """What had the owner saved when it committed each request result?"""

    saved: dict[tuple[str, str], list[Charge]] = field(default_factory=dict)
    headers: dict[str, Assignment] = field(default_factory=dict)
    active: set[str] = field(default_factory=set)
    admissions: dict[str, tuple[str, Owner]] = field(default_factory=dict)
    issued: dict[str, Charge] = field(default_factory=dict)

    def open_segment(self, tick: int, group: str, header: list[str]) -> str:
        # Each range in this run opens one new log with three disks.
        row = Assignment(*header)
        if row.number != "0" or row.start != "0" or group in self.headers:
            raise Conflict(f"tick {tick} wrong origin for log {group}")

        stores = row.copies.split(",")
        if (
            row.writer not in stores
            or len(stores) != 3
            or len(set(stores)) != 3
        ):
            raise Conflict(f"tick {tick} invalid assignment for log {group}")

        self.headers[group] = row
        return row.generation

    def observe(self, event: Event) -> None:
        match event.kind, event.fields:
            case "accept", [request, key, group, generation, _]:
                self.admissions[request] = key, Owner(group, generation)
            case "segment", [log, *header]:
                if log not in self.headers:
                    raise Missing(
                        f"tick {event.tick} journal header for log {log}"
                    )
                if Assignment(*header) != self.headers[log]:
                    raise Conflict(f"tick {event.tick} changed segment {log}")

                self.active.add(log)
            case "save", [copy, request, key, name, log, offset]:
                disk = self.saved.setdefault((log, copy), [])
                if int(offset) != len(disk):
                    raise Conflict(
                        f"tick {event.tick} disk {copy} expected offset {len(disk)}"
                    )

                disk.append(Charge(request, key, name, log, offset))
            case "ack", [log, _, copy, length]:
                if int(length) > len(self.saved.get((log, copy), [])):
                    raise Conflict(f"tick {event.tick} ACK beyond disk {copy}")
            case "issue" | "reply", [request, *_]:
                if request not in self.issued:
                    raise Missing(f"tick {event.tick} issue {request}")
                if self.issued[request] != Charge(*event.fields):
                    raise Conflict(
                        f"tick {event.tick} wrong result for request {request}"
                    )
            case _:
                # Other observations belong to the map and repair checks.
                return

    def issue(self, tick: int, group: str, charge: Charge) -> None:
        request, log = charge.request, charge.log
        if request in self.issued or group != log:
            raise Conflict(
                f"tick {tick} second charge or wrong log for {request}"
            )
        if log not in self.active:
            raise Missing(f"tick {tick} active copies")
        if request not in self.admissions:
            raise Missing(f"tick {tick} admission {request}")

        assignment = self.headers[log]
        owner = Owner(log, assignment.generation)
        if self.admissions[request] != (charge.key, owner):
            raise Conflict(f"tick {tick} wrong owner for {request}")

        offset = int(charge.offset)
        for copy in assignment.copies.split(","):
            disk = self.saved.get((log, copy), [])
            if not 0 <= offset < len(disk):
                raise Missing(f"tick {tick} save on disk {copy}")
            if disk[offset] != charge:
                raise Conflict(f"tick {tick} wrong charge on disk {copy}")

        self.issued[request] = charge


@dataclass
class Journal:
    length: int = 0
    leader: str | None = None
    term: int = 0
    has_image: bool = False


def journal(events: Iterable[Event]) -> None:
    directory = Directory()
    requests = Requests()
    groups: dict[str, Journal] = {}
    commits: set[tuple[str, ...]] = set()

    for event in events:
        fields = event.fields
        if event.kind == "raft":
            peer, term, length, action, group, *record = fields
            state = groups.setdefault(group, Journal())
            if action == "put":
                state.length += 1
                commits.add((group, *record))
                match record:
                    case ["row", start, stop, "segment", *header]:
                        generation = requests.open_segment(
                            event.tick, group, header
                        )
                        directory.row(
                            event.tick, start, stop, group, generation
                        )
                    case ["activate", operation, "segment", *header]:
                        generation = requests.open_segment(
                            event.tick, group, header
                        )
                        commits.add((group, "activate", operation, generation))
                    case [
                        "intent",
                        operation,
                        expected,
                        roster,
                        sources,
                        targets,
                    ]:
                        directory.intent(
                            event.tick,
                            group,
                            operation,
                            expected,
                            roster,
                            sources,
                            targets,
                        )
                    case ["prepare", operation]:
                        directory.prepare(event.tick, group, operation)
                    case ["commit", operation]:
                        directory.commit(event.tick, group, operation)
                    case ["image", *entries]:
                        if charges(entries) != list(requests.issued.values()):
                            raise Conflict(
                                f"tick {event.tick} request results changed"
                            )

                        state.has_image = True
                    case ["issue", *charge]:
                        requests.issue(event.tick, group, Charge(*charge))
                    case ["stop"] | ["seal", _] | ["freeze" | "reserve", _, _]:
                        pass
                    case ["publish" | "retire", _, _, _]:
                        pass
                    case _:
                        raise ValueError(
                            f"tick {event.tick} unknown journal entry"
                        )
            elif action == "crash":
                if (
                    state.leader is None
                    or state.leader == peer
                    or int(term) <= state.term
                ):
                    raise Conflict(f"tick {event.tick} stale leader")
            elif action == "snapshot":
                if not state.has_image:
                    raise Missing(f"tick {event.tick} no request image")
            elif action not in ("cut", "heal", "read"):
                raise ValueError("unknown metadata request")

            if int(length) != state.length:
                raise Missing(f"tick {event.tick} journal {group}")

            state.leader = peer
            state.term = int(term)

        elif event.kind == "grant":
            key, group, generation, _ = fields
            directory.grant(event.tick, int(key), Owner(group, generation))
        elif event.kind == "map":
            directory.publish(event.tick, *fields)
        elif event.kind == "retire":
            operation, key, group, generation, _ = fields
            if (group, "freeze", operation, generation) not in commits:
                raise Missing(f"tick {event.tick} retirement")

            owner = Owner(group, generation)
            directory.retire(event.tick, operation, int(key), owner)
        elif event.kind == "activate":
            operation, key, group, generation, _, _ = fields
            if (group, "activate", operation, generation) not in commits:
                raise Missing(f"tick {event.tick} activation")

            owner = Owner(group, generation)
            directory.activate(event.tick, operation, int(key), owner)
        elif event.kind == "seal":
            log, length, _ = fields
            if (log, "seal", length) not in commits:
                raise Missing(f"tick {event.tick} seal")
        else:
            requests.observe(event)

    if not requests.issued:
        raise Missing("committed charges")

    directory.finish()


def spares(events: Iterable[Event]) -> None:
    slots: dict[str, str] = {}
    reserved: set[tuple[str, str]] = set()

    for event in events:
        match event.kind, event.fields:
            case "raft", [_, _, _, "put", "10", "reserve", store, plan]:
                if slots.setdefault(store, plan) != plan:
                    raise Conflict(
                        f"tick {event.tick} two plans for disk {store}"
                    )
            case "reserve", [store, plan, result]:
                if store not in slots:
                    raise Missing(f"tick {event.tick} reservation")
                expected = "granted" if slots[store] == plan else "busy"
                if result != expected:
                    raise Conflict(
                        f"tick {event.tick} expected {expected} for {plan}"
                    )
                if result == "granted":
                    reserved.add((store, plan))
            case "copy", [_, store, plan, *_] if (store, plan) not in reserved:
                raise Conflict(f"tick {event.tick} unreserved disk {store}")
            case _:
                continue

    if not slots:
        raise Missing("reservations")


@dataclass
class Replicas:
    """Track the replica set and the evidence for its current revision."""

    active: set[str]
    required: int = field(init=False)
    seal: list[bytes] | None = None
    revision: int = 0
    retired: str | None = None
    verified: set[str] = field(default_factory=set)

    def __post_init__(self) -> None:
        self.required = len(self.active)

    def advance(self, tick: int, revision: int) -> None:
        if revision != self.revision + 1:
            raise Conflict(f"tick {tick} stale revision")

        # A new revision needs fresh inventory before another removal.
        self.revision = revision
        self.retired = None
        self.verified.clear()


def copies(events: Iterable[Event]) -> None:
    disks: dict[tuple[str, str], list[bytes]] = {}
    replicas: dict[str, Replicas] = {}
    deleted = False

    for event in events:
        match event.kind, event.fields:
            case "segment", [log, _, _, _, _, stores]:
                replicas[log] = Replicas(set(stores.split(",")))
            case "save", [store, *record]:
                charge = Charge(*record)
                disks.setdefault((charge.log, store), []).append(
                    charge.encode()
                )
            case "suffix", [log, store, request]:
                disks.setdefault((log, store), []).append(request.encode())
            case "seal", [log, length, responders]:
                reports = [
                    disks.get((log, peer), []) for peer in responders.split(",")
                ]
                shortest = min(reports, key=len)
                if len(shortest) != int(length) or any(
                    disk[: len(shortest)] != shortest for disk in reports
                ):
                    raise Conflict(f"tick {event.tick} bad seal")
                if log not in replicas:
                    raise Missing(f"tick {event.tick} segment {log}")

                replicas[log].seal = shortest.copy()
            case "trim", [log, store, before, after]:
                state = replicas.get(log)
                disk = disks.get((log, store))
                if state is None or state.seal is None or disk is None:
                    raise Missing(f"tick {event.tick} trim evidence")

                if len(disk) != int(before) or disk[: int(after)] != state.seal:
                    raise Conflict(f"tick {event.tick} unsafe trim")

                disks[log, store] = disk[: int(after)]
            case "copy", [log, store, _, moved, *entries]:
                records = [item.encode() for item in charges(entries)]
                if sum(map(len, records)) != int(moved):
                    raise Conflict(f"tick {event.tick} repair byte count")

                disks[log, store] = records
            case "raft", [
                _,
                _,
                _,
                "put",
                "10",
                "publish" | "retire" as change,
                log,
                store,
                revision,
            ]:
                state = replicas.get(log)
                if state is None or state.seal is None:
                    raise Missing(f"tick {event.tick} sealed segment {log}")

                state.advance(event.tick, int(revision))
                if change == "publish":
                    if disks.get((log, store)) != state.seal:
                        raise Conflict(f"tick {event.tick} short copy")

                    state.active.add(store)
                else:
                    if store not in state.active:
                        raise Conflict(
                            f"tick {event.tick} unknown disk {store}"
                        )

                    state.active.remove(store)
                    state.retired = store
            case "inventory", [log, revision, store, *entries]:
                state = replicas.get(log)
                if state is None or state.seal is None:
                    raise Missing(f"tick {event.tick} seal {log}")
                if int(revision) != state.revision:
                    raise Conflict(f"tick {event.tick} stale inventory")

                records = [item.encode() for item in charges(entries)]
                if (
                    records != state.seal
                    or disks.get((log, store)) != state.seal
                ):
                    raise Conflict(f"tick {event.tick} bad copy {store}")

                state.verified.add(store)
            case "erase", [log, revision, store]:
                state = replicas.get(log)
                if (
                    state is None
                    or state.retired != store
                    or state.revision != int(revision)
                ):
                    raise Conflict(f"tick {event.tick} stale delete")
                if store in state.active or len(state.active) < state.required:
                    raise Conflict(f"tick {event.tick} last required copy")

                missing = state.active - state.verified
                if missing:
                    raise Missing(f"tick {event.tick} inventory {min(missing)}")
                if (log, store) not in disks:
                    raise Missing(f"tick {event.tick} disk {store}")

                del disks[log, store]
                deleted = True
            case _:
                continue

    if not deleted:
        raise Missing("retirement")


def continuous(events: Iterable[Event]) -> Iterator[Event]:
    for event in events:
        if event.kind == "gap" and event.fields == ["source"]:
            raise Missing(f"source event at {event.tick}")
        yield event


def report(
    check: Callable[[Iterable[Event]], None], events: list[Event]
) -> str:
    try:
        check(continuous(events))
    except Missing as problem:
        return f"missing {problem}"
    except Conflict as problem:
        return f"fail {problem}"
    return "pass"


@dataclass(frozen=True)
class Findings:
    """Each claim has its own verdict, even in a partial recording."""

    lists: str
    results: str
    issue: str
    ownership: str
    lineage: str
    journal: str
    spares: str
    copies: str


def replay(paths: list[Path]) -> Iterator[tuple[str, Findings]]:
    output = subprocess.check_output(
        [
            "lake",
            "env",
            "lean",
            "-DwarningAsError=true",
            "--run",
            CHECKER,
            *paths,
        ],
        cwd=ROOT,
        text=True,
    )
    lines = iter(output.splitlines())
    for path in paths:
        header, events = recording(path)
        if next(lines) != header:
            raise ValueError("mismatched check")

        claims = dict(next(lines).split(" ", 1) for _ in range(5))
        findings = Findings(
            **claims,
            journal=report(journal, events),
            spares=report(spares, events),
            copies=report(copies, events),
        )
        yield header, findings


if __name__ == "__main__":
    for scope, findings in replay(
        [Path(arg).resolve() for arg in sys.argv[1:]]
    ):
        print(scope)
        for claim, finding in asdict(findings).items():
            print(f"  {claim}: {finding}")
