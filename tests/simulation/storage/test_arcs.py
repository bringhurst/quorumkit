"""Does the ring agree with a walk through the keys?

A walk visits its first key and stops just before visiting its end.
Equal ends take a full turn. On the wide ring one sample per run of
keys between consecutive endpoints covers every change of owner.
"""

import itertools
import subprocess
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
WIDE = 2**64
EDGES = [0, 1, 2, 2**63 - 1, 2**63, WIDE - 2, WIDE - 1]


def walk(keys, start, end):
    index = keys.index(start)
    turn = keys[index:] + keys[:index]
    if end == start:
        return set(turn)

    return set(turn[: turn.index(end)])


def halves(start, cut, end):
    return f"{start}:{cut}:{cut}:{end}"


class ArcTest(unittest.TestCase):
    def check_ring(self, lines, size, keys):
        arcs = list(itertools.product(keys, repeat=2))
        sets = {arc: walk(keys, *arc) for arc in arcs}

        for start, end in arcs:
            header, first, last, width, hits, half, pairs, *cuts = next(lines).split()
            self.assertEqual((int(header), int(first), int(last)), (size, start, end))

            expected = sets[start, end]
            count = (end - start) % size or size
            self.assertEqual(int(width), count)
            self.assertEqual(
                hits, "".join("1" if key in expected else "0" for key in keys)
            )

            mid = (start + count // 2) % size
            self.assertEqual(half, "-" if count % 2 else halves(start, mid, end))
            self.assertEqual(len(cuts), len(keys))
            for key, result in zip(keys, cuts, strict=True):
                if key in expected and key != start:
                    self.assertEqual(result, halves(start, key, end))
                else:
                    self.assertEqual(result, "-")

            self.assertEqual(len(pairs), len(arcs))
            for other, flags in zip(arcs, pairs, strict=True):
                shared = expected & sets[other]
                subset = expected <= sets[other]
                adjacent = not shared and end == other[0]
                bits = int(bool(shared)) + 2 * subset + 4 * adjacent
                self.assertEqual(flags, str(bits), (size, start, end, other))

    def test_all_endpoints(self):
        program = Path(__file__).with_name("Arcs.lean").resolve()
        run = subprocess.run(
            ["lake", "env", "lean", "-DwarningAsError=true", "--run", str(program)],
            check=True,
            text=True,
            stdout=subprocess.PIPE,
            cwd=ROOT,
        )

        lines = iter(run.stdout.splitlines())
        self.check_ring(lines, 2, list(range(2)))
        self.check_ring(lines, 16, list(range(16)))
        self.check_ring(lines, WIDE, EDGES)
        self.assertIsNone(next(lines, None))

    def test_closed_end(self):
        keys = [0, 1]
        first = walk(keys, 0, 1)
        second = walk(keys, 1, 0)
        self.assertFalse(first & second)

        first.add(1)
        self.assertEqual(first & second, {1})


if __name__ == "__main__":
    unittest.main()
