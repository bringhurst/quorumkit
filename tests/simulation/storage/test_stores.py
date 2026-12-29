"""Does each ranking find an assignment exactly when one exists?"""

import itertools
from dataclasses import dataclass

from search import run

HOST = (1, 1, 2, 3, 4, 5)
RACK = (1, 1, 1, 2, 3, 4)
ZONE = (1, 1, 1, 1, 2, 3)


@dataclass(frozen=True)
class Case:
    # The first two masks index stores. The third indexes hosts from one.
    present: int
    full: int
    down: int
    racks: int
    zones: int

    def placements(self) -> set[tuple[int, ...]]:
        available = self.present & ~self.full
        usable = [
            store
            for store, host in enumerate(HOST)
            if available & (1 << store) and not self.down & (1 << (host - 1))
        ]
        return {
            choice
            for choice in itertools.combinations(usable, 3)
            if len({HOST[store] for store in choice}) == 3
            and len({RACK[store] for store in choice}) >= self.racks
            and len({ZONE[store] for store in choice}) >= self.zones
        }


def test_inventory() -> None:
    cases = {(mask, 0, 0) for mask in range(64)}
    cases.update(itertools.product([63], range(64), range(32)))
    missing = {
        Case(*case, racks, zones)
        for case in cases
        for racks, zones in [(1, 1), (3, 2), (3, 3)]
    }
    differences = 0

    for line in run("Stores.lean", []):
        *inputs, random, weighted, nearby, accepted = line.split()
        case = Case(*map(int, inputs))
        assert case in missing
        missing.remove(case)

        possible = case.placements()
        checked = {
            tuple(map(int, answer.split(",")))
            for answer in accepted.split(":")
            if answer != "-"
        }
        assert checked == possible, line

        for answer in (random, weighted, nearby):
            if answer == "-":
                assert not possible, line
            else:
                placement = tuple(sorted(map(int, answer.split(","))))
                assert placement in possible, line

        differences += random != weighted

    assert not missing
    assert differences > 0
