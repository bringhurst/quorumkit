"""Run the same district with a model journal or a three-voter service."""

import subprocess
import sys
from collections.abc import Iterator
from dataclasses import asdict, replace
from pathlib import Path

from replay import ROOT, Event, recording, replay

SAVED = Path(__file__).resolve().parent / "recordings"
OUT = ROOT / ".lake/build/recordings"
HOSTS = {
    "model": [],
    "native": [".lake/build/smoke-cmake/registry_metadata"],
    "java": [
        "java",
        "--enable-native-access=ALL-UNNAMED",
        "-Djava.library.path=api/java/build/native",
        "-cp",
        "api/java/build/libs/quorumkit-examples.jar:api/java/build/libs/quorumkit-all.jar",
        "org.quorumkit.registry.Metadata",
    ],
}


def observations(source: Path) -> Iterator[Event]:
    # Different elections can implement the same journal. The offline
    # check verifies the term and voter change on the actual crash.
    _, events = recording(source)
    for event in events:
        if event.kind == "raft":
            event = replace(event, fields=event.fields[2:])

        yield event


def compare(path: Path, reference: Path) -> None:
    for got, expected in zip(
        observations(path), observations(reference), strict=True
    ):
        if got != expected:
            raise ValueError(f"{path}: expected {expected}, got {got}")


def metrics(path: Path) -> str:
    _, events = recording(path)
    started = {}
    saves = 0
    latency = []
    moved = 0
    frozen = None
    resumed = None

    for event in events:
        if event.kind == "call":
            started[event.fields[0]] = event.tick
        elif event.kind == "reply":
            latency.append(event.tick - started[event.fields[0]])
        elif event.kind == "retire" and frozen is None:
            frozen = event.tick
        elif event.kind == "accept" and frozen is not None and resumed is None:
            resumed = event.tick
        elif event.kind == "copy":
            moved += int(event.fields[3])
            saves += 1
        elif event.kind in ("save", "suffix", "fence", "trim"):
            saves += 1

    if frozen is None or resumed is None:
        raise ValueError("no handoff")

    return (
        f"reply ticks {latency}, resume {resumed - frozen} ticks, "
        f"{saves} disk saves, {moved} repair bytes"
    )


def run(host: str) -> None:
    destination = OUT / host
    command = [
        "lake",
        "env",
        "lean",
        "-DwarningAsError=true",
        "--run",
        "lean/examples/storage/District.lean",
        host,
        str(destination),
        *HOSTS[host],
    ]
    subprocess.run(command, cwd=ROOT, check=True, timeout=90)

    caller = destination / "caller.case"
    operator = destination / "operator.case"

    for path in (caller, operator):
        compare(path, SAVED / "model" / path.name)

    for scope, results in replay([caller, operator]):
        for claim, result in asdict(results).items():
            visible = scope.endswith("operator") or claim in (
                "lists",
                "receipts",
            )
            if not (
                result == "pass" if visible else result.startswith("missing")
            ):
                raise ValueError(f"{scope}: {claim}: {result}")

    print(f"{host}: {metrics(operator)}", flush=True)


if __name__ == "__main__":
    for source in sys.argv[1:] or ["model", "native"]:
        run(source)
