"""Run the same shop with a model journal or a three-voter service."""

import subprocess
import sys
from dataclasses import asdict
from pathlib import Path

from replay import ROOT, recording, replay

SAVED = Path(__file__).resolve().parent / "shop"
OUT = ROOT / ".lake/build/shop"
HOSTS = {
    "model": [],
    "native": [".lake/build/smoke-cmake/shop_metadata"],
    "java": [
        "java",
        "--enable-native-access=ALL-UNNAMED",
        "-Djava.library.path=api/java/build/native",
        "-cp",
        "api/java/build/libs/quorumkit-examples.jar:api/java/build/libs/quorumkit-all.jar",
        "org.quorumkit.registry.Metadata",
    ],
}


def compare(path, reference):
    # Different elections can implement the same journal. The offline
    # check verifies the term and voter change on the actual crash.
    def observations(source):
        for event in recording(source)[1]:
            fields = event.fields[2:] if event.kind == "raft" else event.fields
            yield event.tick, event.kind, fields

    for got, expected in zip(
        observations(path), observations(reference), strict=True
    ):
        if got != expected:
            raise ValueError(f"{path}: expected {expected}, got {got}")


def metrics(path):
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


def run(host):
    destination = OUT / host
    command = [
        "lake",
        "env",
        "lean",
        "-DwarningAsError=true",
        "--run",
        "lean/examples/storage/Shop.lean",
        host,
        destination,
        *HOSTS[host],
    ]
    subprocess.run(command, cwd=ROOT, check=True, timeout=90)

    customer, operator = [
        destination / f"{view}.case" for view in ("customer", "operator")
    ]
    for path in (customer, operator):
        compare(path, SAVED / "model" / path.name)

    for scope, results in replay([customer, operator]):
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
