"""Which schedule first breaks the promise?

Visit each state on its shortest path. Replay each outgoing edge from
that path. Save the complete input and observation at every edge. No
random choices or time limits enter the search.
"""

import subprocess
from collections import deque
from dataclasses import dataclass
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]


@dataclass(frozen=True)
class Search:
    paths: list[tuple[str, ...]]
    states: int
    depth: int
    terminals: int

    def summary(self) -> str:
        return (
            f"{self.states} states, {len(self.paths) - 1} transitions, "
            f"depth {self.depth}, {self.terminals} terminals, 0 cutoffs"
        )


def explore(start, choices):
    paths: list[tuple[str, ...]] = [()]
    queue = deque([(start, paths[0])])
    seen = {start}
    depth = terminals = 0

    while queue:
        state, path = queue.popleft()
        depth = max(depth, len(path))
        edges = list(choices(state))
        if not edges:
            terminals += 1

        for event, after in edges:
            route = (*path, event)
            paths.append(route)
            if after not in seen:
                seen.add(after)
                queue.append((after, route))

    return Search(paths, len(seen), depth, terminals)


def run(model, requests, *args):
    program = Path(__file__).resolve().parent / model
    answers = subprocess.check_output(
        [
            "lake",
            "env",
            "lean",
            "-DwarningAsError=true",
            "--run",
            str(program),
            *args,
        ],
        cwd=ROOT,
        input="\n".join(requests) + "\n",
        text=True,
    )
    return answers.splitlines()


def compare(expected, replay):
    for line, (left, right) in enumerate(zip(expected, replay, strict=True), 1):
        if left != right:
            raise ValueError(f"line {line}: expected {left!r}, got {right!r}")
