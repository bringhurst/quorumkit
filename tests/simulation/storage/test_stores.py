"""Can either ranking find an assignment exactly when one exists?"""

import itertools
import unittest

from search import run

HOST = (1, 1, 2, 3, 4, 5)
RACK = (1, 1, 1, 2, 3, 4)
ZONE = (1, 1, 1, 1, 2, 3)


def placements(present, full, down, racks, zones):
    usable = [
        store
        for store, host in enumerate(HOST)
        if (present & ~full) & (1 << store) and not down & (1 << (host - 1))
    ]
    return {
        choice
        for choice in itertools.combinations(usable, 3)
        if len({HOST[store] for store in choice}) == 3
        and len({RACK[store] for store in choice}) >= racks
        and len({ZONE[store] for store in choice}) >= zones
    }


class StoreTest(unittest.TestCase):
    def test_inventory(self):
        cases = {(mask, 0, 0) for mask in range(64)}
        cases.update(itertools.product([63], range(64), range(32)))
        missing = {
            (*case, *policy) for case in cases for policy in [(1, 1), (3, 2), (3, 3)]
        }
        differences = 0

        for line in run("Stores.lean", []):
            *inputs, random, weighted = line.split()
            case = tuple(map(int, inputs))
            self.assertIn(case, missing)
            missing.remove(case)
            possible = placements(*case)
            for answer in (random, weighted):
                if answer == "-":
                    self.assertFalse(possible, line)
                else:
                    self.assertIn(
                        tuple(sorted(map(int, answer.split(",")))), possible, line
                    )
            differences += random != weighted

        self.assertFalse(missing)
        self.assertGreater(differences, 0)


if __name__ == "__main__":
    unittest.main()
