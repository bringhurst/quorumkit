"""Which keys did the directory commit to each child?

Walk the ring one key at a time. The journal must account for all 16
keys before the first grant. A split or merge replaces just its sources.
Check the addresses in the intent against both sides of the handoff.
"""

from dataclasses import dataclass, field
from enum import Enum, auto


class Conflict(Exception):
    """Two observations disagree."""


class Missing(Exception):
    """The recorder cannot establish this claim."""


@dataclass(frozen=True)
class Owner:
    group: str
    generation: str


def assignments(rows: str, tick: int) -> dict[int, Owner]:
    result: dict[int, Owner] = {}
    for row in rows.split(","):
        start, stop, group, generation = row.split(":")
        key, end = int(start), int(stop)
        if key not in range(16) or end not in range(16):
            raise ValueError("bad endpoint")

        # Visit at least one key. Equal endpoints describe a full ring.
        owner = Owner(group, generation)
        while True:
            if key in result:
                raise Conflict(f"tick {tick} duplicate owner for key {key}")

            result[key] = owner
            key = (key + 1) % 16
            if key == end:
                break

    return result


class Phase(Enum):
    PREPARING = auto()
    COMMITTED = auto()
    PUBLISHED = auto()


@dataclass
class Change:
    """Remove each source on retirement and each target on activation."""

    sources: dict[int, Owner]
    targets: dict[int, Owner]
    participants: set[str]
    prepared: set[str] = field(default_factory=set)
    phase: Phase = Phase.PREPARING


@dataclass
class Directory:
    current: dict[int, Owner] = field(default_factory=dict)
    initial: set[int] = field(default_factory=set)
    changes: dict[str, Change] = field(default_factory=dict)
    version: int = 0

    def row(
        self, tick: int, start: str, stop: str, group: str, generation: str
    ) -> None:
        keys = assignments(f"{start}:{stop}:{group}:{generation}", tick)
        if self.current.keys() & keys.keys():
            raise Conflict(f"tick {tick} overlapping rows")

        self.current.update(keys)

    def grant(self, tick: int, key: int, owner: Owner) -> None:
        if len(self.current) != 16:
            raise Missing(f"tick {tick} initial map")
        if self.current.get(key) != owner:
            raise Conflict(f"tick {tick} wrong grant for key {key}")

        self.initial.add(key)

    def intent(
        self,
        tick: int,
        group: str,
        operation: str,
        expected: str,
        roster: str,
        old: str,
        new: str,
    ) -> None:
        if (
            group != "10"
            or operation in self.changes
            or int(expected) != self.version
        ):
            raise Conflict(f"tick {tick} stale intent")

        members = roster.split(",")
        if not all(members) or len(set(members)) != len(members):
            raise ValueError("bad participant list")
        if len(self.initial) != 16:
            raise Missing(f"tick {tick} initial grants")

        sources = assignments(old, tick)
        targets = assignments(new, tick)
        if targets.keys() != sources.keys():
            raise Conflict(f"tick {tick} changed extent")

        # A change to either boundary needs both neighbors, even if
        # neither receives a key. Include each new owner as well.
        needed = {owner.group for owner in targets.values()}
        for key, owner in sources.items():
            if owner != self.current[key] or int(
                targets[key].generation
            ) <= int(owner.generation):
                raise Conflict(f"tick {tick} stale assignment for key {key}")

            for neighbor in (key - 1, key, key + 1):
                needed.add(self.current[neighbor % 16].group)

        if not needed.issubset(members):
            raise Conflict(f"tick {tick} missing participant")

        self.changes[operation] = Change(sources, targets, set(members))

    def change(self, tick: int, operation: str) -> Change:
        if operation not in self.changes:
            raise Missing(f"tick {tick} intent {operation}")

        return self.changes[operation]

    def prepare(self, tick: int, group: str, operation: str) -> None:
        self.change(tick, operation).prepared.add(group)

    def commit(self, tick: int, group: str, operation: str) -> None:
        change = self.change(tick, operation)
        if group != "10" or change.prepared != change.participants:
            raise Conflict(f"tick {tick} incomplete prepare roster")

        # A replayed decision cannot undo publication.
        if change.phase == Phase.PREPARING:
            change.phase = Phase.COMMITTED

    def retire(self, tick: int, operation: str, key: int, owner: Owner) -> None:
        change = self.change(tick, operation)
        if change.sources.pop(key, None) != owner or self.current[key] != owner:
            raise Conflict(f"tick {tick} wrong retirement for key {key}")

    def publish(self, tick: int, operation: str, version: str) -> None:
        change = self.changes.get(operation)
        if change is None or change.phase == Phase.PREPARING:
            raise Missing(f"tick {tick} map decision")
        if int(version) != self.version + 1:
            raise Conflict(f"tick {tick} map version")
        if change.phase == Phase.PUBLISHED:
            raise Conflict(f"tick {tick} repeated map change")
        if change.sources:
            raise Missing(
                f"tick {tick} retirement for key {min(change.sources)}"
            )

        self.version += 1
        self.current.update(change.targets)
        change.phase = Phase.PUBLISHED

    def activate(
        self, tick: int, operation: str, key: int, owner: Owner
    ) -> None:
        change = self.changes.get(operation)
        if change is None or change.phase != Phase.PUBLISHED:
            raise Missing(f"tick {tick} map change {operation}")

        if change.targets.pop(key, None) != owner or self.current[key] != owner:
            raise Conflict(f"tick {tick} wrong successor for key {key}")

    def finish(self) -> None:
        phases = {change.phase for change in self.changes.values()}
        if Phase.COMMITTED in phases:
            raise Missing("map publication")
        if Phase.PUBLISHED not in phases:
            raise Missing("committed map")

        for operation, change in sorted(self.changes.items()):
            if change.phase == Phase.PUBLISHED and change.targets:
                key = min(change.targets)
                raise Missing(f"activation {operation} for key {key}")
