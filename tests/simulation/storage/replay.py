"""Replay one district recording. No voter, model or network participates.

Lean reads the original events for the log, receipt and grant checks.
Here we check the district's journal links, disk copies and reservation book.
Start with empty disks, an empty allocator and one journal per group.
"""

import subprocess
import sys
from dataclasses import dataclass
from pathlib import Path

from assignments import Conflict, Directory, Missing

ROOT = Path(__file__).resolve().parents[3]
CHECKER = ROOT / "lean/examples/history_checks/Recordings.lean"


@dataclass(frozen=True)
class Event:
    tick: int
    kind: str
    fields: list[str]


def recording(path):
    header, *lines = path.read_text(encoding="utf-8").splitlines()
    version, host, view = header.split()
    if version != "registry2" or host not in ("model", "native", "java"):
        raise ValueError("unknown format")
    if view not in ("operator", "caller"):
        raise ValueError("unknown view")

    events = []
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


def charges(fields):
    records = [tuple(record.split()) for record in " ".join(fields).split(",")]
    if any(len(record) != 5 for record in records):
        raise ValueError("bad request image")
    return records


class Requests:
    """What had the owner saved when it committed each request result?"""

    def __init__(self):
        self.saved = {}
        self.headers = {}
        self.active = {}
        self.admissions = {}
        self.issued = {}

    def open_segment(self, tick, group, header):
        # Each range in this run opens one new log with three disks.
        generation, number, start, writer, copies = header
        stores = copies.split(",")
        if number != "0" or start != "0" or group in self.headers:
            raise Conflict(f"tick {tick} wrong origin for log {group}")
        if writer not in stores or len(stores) != 3 or len(set(stores)) != 3:
            raise Conflict(f"tick {tick} invalid assignment for log {group}")

        self.headers[group] = header
        return generation

    def observe(self, event):
        match event.kind, event.fields:
            case "accept", [request, key, group, generation, _]:
                self.admissions[request] = (key, group, generation)
            case "segment", [log, *header]:
                if log not in self.headers:
                    raise Missing(f"tick {event.tick} journal header for log {log}")
                if header != self.headers[log]:
                    raise Conflict(f"tick {event.tick} changed segment {log}")
                generation, _, _, _, copies = header
                self.active[log] = (generation, copies.split(","))
            case "save", [copy, request, key, name, log, offset]:
                disk = self.saved.setdefault((log, copy), [])
                if int(offset) != len(disk):
                    raise Conflict(
                        f"tick {event.tick} disk {copy} expected offset {len(disk)}"
                    )
                disk.append((request, key, name, log, offset))
            case "ack", [log, _, copy, length]:
                if int(length) > len(self.saved.get((log, copy), [])):
                    raise Conflict(f"tick {event.tick} ACK beyond disk {copy}")
            case "issue" | "reply", [request, *_]:
                if request not in self.issued:
                    raise Missing(f"tick {event.tick} issue {request}")
                if self.issued[request] != tuple(event.fields):
                    raise Conflict(f"tick {event.tick} wrong receipt {request}")

    def issue(self, tick, group, charge):
        request, key, _, log, offset = charge
        if request in self.issued or group != log:
            raise Conflict(f"tick {tick} second charge or wrong log for {request}")
        if log not in self.active:
            raise Missing(f"tick {tick} active copies")
        if request not in self.admissions:
            raise Missing(f"tick {tick} admission {request}")

        generation, copies = self.active[log]
        if self.admissions[request] != (key, log, generation):
            raise Conflict(f"tick {tick} wrong owner for {request}")
        for copy in copies:
            disk = self.saved.get((log, copy), [])
            if len(disk) <= int(offset):
                raise Missing(f"tick {tick} save on disk {copy}")
            if disk[int(offset)] != charge:
                raise Conflict(f"tick {tick} wrong charge on disk {copy}")
        self.issued[request] = charge


def journal(events):
    directory = Directory()
    requests = Requests()
    lengths = {}
    leaders = {}
    commits = set()
    images = set()

    for event in events:
        fields = event.fields
        if event.kind == "raft":
            peer, term, length, action, group, *record = fields
            if action == "put":
                lengths[group] = lengths.get(group, 0) + 1
                commits.add((group, *record))
                match record:
                    case ["row", start, stop, "segment", *header]:
                        generation = requests.open_segment(event.tick, group, header)
                        directory.row(event.tick, start, stop, group, generation)
                    case ["activate", operation, "segment", *header]:
                        generation = requests.open_segment(event.tick, group, header)
                        commits.add((group, "activate", operation, generation))
                    case ["intent", operation, expected, roster, sources, targets]:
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
                            raise Conflict(f"tick {event.tick} request results changed")
                        images.add(group)
                    case ["issue", *charge]:
                        requests.issue(event.tick, group, tuple(charge))
                    case ["stop"] | ["seal", _] | ["freeze" | "reserve", _, _]:
                        pass
                    case ["publish" | "retire", _, _, _]:
                        pass
                    case _:
                        raise ValueError(f"tick {event.tick} unknown journal entry")
            elif action == "crash":
                if (
                    group not in leaders
                    or leaders[group][0] == peer
                    or int(term) <= leaders[group][1]
                ):
                    raise Conflict(f"tick {event.tick} stale leader")
            elif action == "snapshot":
                if group not in images:
                    raise Missing(f"tick {event.tick} no request image")
            elif action not in ("cut", "heal", "read"):
                raise ValueError("unknown metadata request")

            if int(length) != lengths.get(group, 0):
                raise Missing(f"tick {event.tick} journal {group}")
            leaders[group] = (peer, int(term))

        elif event.kind == "grant":
            key, group, generation, _ = fields
            directory.grant(event.tick, key, group, generation)
        elif event.kind == "map":
            directory.publish(event.tick, *fields)
        elif event.kind == "retire":
            operation, key, group, generation, _ = fields
            if (group, "freeze", operation, generation) not in commits:
                raise Missing(f"tick {event.tick} retirement")
            directory.retire(event.tick, operation, key, group, generation)
        elif event.kind == "activate":
            operation, key, group, generation, _, _ = fields
            if (group, "activate", operation, generation) not in commits:
                raise Missing(f"tick {event.tick} activation")
            directory.activate(event.tick, operation, key, group, generation)
        elif event.kind == "seal":
            log, length, _ = fields
            if (log, "seal", length) not in commits:
                raise Missing(f"tick {event.tick} seal")
        else:
            requests.observe(event)

    if not requests.issued:
        raise Missing("committed charges")
    directory.finish()


def spares(events):
    slots = {}
    reserved = set()
    for event in events:
        match event.kind, event.fields:
            case "raft", [_, _, _, "put", "10", "reserve", store, plan]:
                if slots.setdefault(store, plan) != plan:
                    raise Conflict(f"tick {event.tick} two plans for disk {store}")
            case "reserve", [store, plan, result]:
                if store not in slots:
                    raise Missing(f"tick {event.tick} reservation")
                expected = "granted" if slots[store] == plan else "busy"
                if result != expected:
                    raise Conflict(f"tick {event.tick} expected {expected} for {plan}")
                if result == "granted":
                    reserved.add((store, plan))
            case "copy", [_, store, plan, *_] if (store, plan) not in reserved:
                raise Conflict(f"tick {event.tick} unreserved disk {store}")
    if not slots:
        raise Missing("reservations")


def copies(events):
    disks = {}
    seals = {}
    active = {}
    required = {}
    revisions = {}
    retired = set()
    evidence = set()
    deleted = False

    for event in events:
        match event.kind, event.fields:
            case "segment", [log, _, _, _, _, stores]:
                active[log] = set(stores.split(","))
                required[log] = len(active[log])
                revisions[log] = 0
            case "save", [store, *record]:
                disks.setdefault((record[3], store), []).append(tuple(record))
            case "suffix", [log, store, request]:
                disks.setdefault((log, store), []).append((request,))
            case "seal", [log, length, responders]:
                reports = [disks.get((log, peer), []) for peer in responders.split(",")]
                shortest = min(reports, key=len)
                if len(shortest) != int(length) or any(
                    disk[: len(shortest)] != shortest for disk in reports
                ):
                    raise Conflict(f"tick {event.tick} bad seal")
                seals[log] = shortest.copy()
            case "trim", [log, store, before, after]:
                if log not in seals or (log, store) not in disks:
                    raise Missing(f"tick {event.tick} trim evidence")
                disk = disks[log, store]
                if len(disk) != int(before) or disk[: int(after)] != seals[log]:
                    raise Conflict(f"tick {event.tick} unsafe trim")
                disks[log, store] = disk[: int(after)]
            case "copy", [log, store, _, moved, *entries]:
                records = charges(entries)
                if sum(len(" ".join(item).encode("utf-8")) for item in records) != int(
                    moved
                ):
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
                if log not in revisions or log not in seals:
                    raise Missing(f"tick {event.tick} sealed segment {log}")
                if int(revision) != revisions[log] + 1:
                    raise Conflict(f"tick {event.tick} stale revision")
                revisions[log] = int(revision)
                if change == "publish":
                    if disks.get((log, store)) != seals[log]:
                        raise Conflict(f"tick {event.tick} short copy")
                    active[log].add(store)
                else:
                    if store not in active[log]:
                        raise Conflict(f"tick {event.tick} unknown disk {store}")
                    active[log].remove(store)
                    retired.add((log, revision, store))
            case "inventory", [log, revision, store, *entries]:
                if log not in seals:
                    raise Missing(f"tick {event.tick} seal {log}")
                if int(revision) != revisions[log]:
                    raise Conflict(f"tick {event.tick} stale inventory")
                if (
                    charges(entries) != seals[log]
                    or disks.get((log, store)) != seals[log]
                ):
                    raise Conflict(f"tick {event.tick} bad copy {store}")
                evidence.add((log, revision, store))
            case "erase", [log, revision, store]:
                if (log, revision, store) not in retired or int(revision) != revisions[
                    log
                ]:
                    raise Conflict(f"tick {event.tick} stale delete")
                if store in active[log] or len(active[log]) < required[log]:
                    raise Conflict(f"tick {event.tick} last required copy")
                for peer in sorted(active[log]):
                    if (log, revision, peer) not in evidence:
                        raise Missing(f"tick {event.tick} inventory {peer}")
                if (log, store) not in disks:
                    raise Missing(f"tick {event.tick} disk {store}")
                del disks[log, store]
                deleted = True
    if not deleted:
        raise Missing("retirement")


def continuous(events):
    for event in events:
        if event.kind == "gap" and event.fields == ["source"]:
            raise Missing(f"source event at {event.tick}")
        yield event


def report(check, events):
    try:
        check(continuous(events))
    except Missing as problem:
        return f"missing {problem}"
    except Conflict as problem:
        return f"fail {problem}"
    return "pass"


def replay(paths):
    output = subprocess.check_output(
        ["lake", "env", "lean", "-DwarningAsError=true", "--run", CHECKER, *paths],
        cwd=ROOT,
        text=True,
    )
    lines = iter(output.splitlines())
    for path in paths:
        header, events = recording(path)
        if next(lines) != header:
            raise ValueError("mismatched check")
        results = dict(next(lines).split(" ", 1) for _ in range(5))
        for check in (journal, spares, copies):
            results[check.__name__] = report(check, events)
        yield header, results


if __name__ == "__main__":
    for scope, findings in replay([Path(arg).resolve() for arg in sys.argv[1:]]):
        print(scope)
        for claim, finding in findings.items():
            print(f"  {claim}: {finding}")
