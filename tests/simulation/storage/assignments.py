"""Which keys did the directory commit to each child?

Walk the ring one key at a time. The journal must account for all 16
keys before the first grant. A split or merge replaces just its sources.
Check the addresses in the intent against both sides of the handoff.
"""

from dataclasses import dataclass, field


class Conflict(Exception):
    """Two observations disagree."""


class Missing(Exception):
    """The recorder cannot establish this claim."""


def assignments(rows, tick):
    result = {}
    for row in rows.split(","):
        start, stop, group, generation = row.split(":")
        key = int(start)
        if key not in range(16) or int(stop) not in range(16):
            raise ValueError("bad endpoint")

        while True:
            if key in result:
                raise Conflict(f"tick {tick} duplicate owner for key {key}")
            result[key] = (group, generation)
            key = (key + 1) % 16
            if key == int(stop):
                break
    return result


@dataclass
class Directory:
    current: dict = field(default_factory=dict)
    initial: set = field(default_factory=set)
    sources: dict = field(default_factory=dict)
    targets: dict = field(default_factory=dict)
    participants: dict = field(default_factory=dict)
    prepared: dict = field(default_factory=dict)
    decided: set = field(default_factory=set)
    published: set = field(default_factory=set)
    version: int = 0

    def row(self, tick, start, stop, group, generation):
        keys = assignments(f"{start}:{stop}:{group}:{generation}", tick)
        if self.current.keys() & keys.keys():
            raise Conflict(f"tick {tick} overlapping rows")
        self.current.update(keys)

    def grant(self, tick, key, group, generation):
        if len(self.current) != 16:
            raise Missing(f"tick {tick} initial map")
        if self.current.get(int(key)) != (group, generation):
            raise Conflict(f"tick {tick} wrong grant for key {key}")
        self.initial.add(int(key))

    def intent(self, tick, group, operation, expected, roster, old, new):
        if (
            group != "10"
            or operation in self.participants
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
        for key, owner in sources.items():
            if self.current[key] != owner or int(targets[key][1]) <= int(owner[1]):
                raise Conflict(f"tick {tick} stale assignment for key {key}")

        # Changing a boundary needs both neighbors, even if neither
        # receives a key. Include the groups opening the new ranges.
        needed = {owner for owner, _ in targets.values()}
        for key in sources:
            for neighbor in (key - 1, key, key + 1):
                needed.add(self.current[neighbor % 16][0])
        if not needed.issubset(members):
            raise Conflict(f"tick {tick} missing participant")

        self.sources[operation] = sources
        self.targets[operation] = targets
        self.participants[operation] = set(members)

    def prepare(self, tick, group, operation):
        if operation not in self.participants:
            raise Missing(f"tick {tick} intent {operation}")
        self.prepared.setdefault(operation, set()).add(group)

    def commit(self, tick, group, operation):
        if operation not in self.participants:
            raise Missing(f"tick {tick} intent {operation}")
        participants = self.participants[operation]
        if group != "10" or self.prepared.get(operation) != participants:
            raise Conflict(f"tick {tick} incomplete prepare roster")
        self.decided.add(operation)

    def retire(self, tick, operation, key, group, generation):
        if operation not in self.sources:
            raise Missing(f"tick {tick} intent {operation}")
        owner = self.sources[operation].pop(int(key), None)
        if owner != (group, generation) or owner != self.current[int(key)]:
            raise Conflict(f"tick {tick} wrong retirement for key {key}")

    def publish(self, tick, operation, version):
        if operation not in self.decided:
            raise Missing(f"tick {tick} map decision")
        if int(version) != self.version + 1:
            raise Conflict(f"tick {tick} map version")
        if operation in self.published:
            raise Conflict(f"tick {tick} repeated map change")
        if self.sources[operation]:
            raise Missing(
                f"tick {tick} retirement for key {min(self.sources[operation])}"
            )
        self.version += 1
        self.current.update(self.targets[operation])
        self.published.add(operation)

    def activate(self, tick, operation, key, group, generation):
        if operation not in self.published:
            raise Missing(f"tick {tick} map change {operation}")
        owner = self.targets[operation].pop(int(key), None)
        if owner != (group, generation) or owner != self.current[int(key)]:
            raise Conflict(f"tick {tick} wrong successor for key {key}")

    def finish(self):
        if not self.decided:
            raise Missing("committed map")
        if self.decided != self.published:
            raise Missing("map publication")
        for operation in sorted(self.published):
            pending = self.targets[operation]
            if pending:
                raise Missing(f"activation {operation} for key {min(pending)}")
