"""Check the source's repair decisions at the time of admission.

Start with empty sources. Stream numbers belong to one source and one
recording generation. A disconnect closes all streams on that connection.
The source records each request and answer together in admission order.
"""

import sys
from collections.abc import Iterable
from dataclasses import dataclass, field
from pathlib import Path


@dataclass
class Source:
    limit: int
    first_version: int
    connections: dict[int, int] = field(default_factory=dict)

    def answer(self, stream: int, version: int, present: bool) -> str:
        if not present:
            return "missing"
        if stream in self.connections:
            return "duplicate"
        if (
            version >= self.first_version
            and len(self.connections) >= self.limit
        ):
            return "busy"
        return "accept"


@dataclass(frozen=True)
class Pending:
    source: str
    stream: int
    connection: int
    expected: str


def replay(lines: Iterable[str]) -> str:
    sources: dict[str, Source] = {}
    pending = None

    for number, line in enumerate(lines, 1):
        fields = line.split()
        if fields == ["gap"]:
            return f"missing: line {number}"
        if len(fields) < 2:
            raise ValueError(f"line {number}: expected event and source")

        kind, name, *values = fields
        if pending is not None:
            key = f"{pending.source}/{pending.stream}"
            if kind not in ("accept", "busy", "missing", "duplicate"):
                return f"missing: reply for {key}"
            if name != pending.source or values != [str(pending.stream)]:
                raise ValueError(f"line {number}: wrong reply")
            if kind != pending.expected:
                return f"line {number}: {key} got {kind}, expected {pending.expected}"

            if kind == "accept":
                sources[name].connections[pending.stream] = pending.connection

            pending = None
            continue

        if kind == "policy":
            limit, first_version = map(int, values)
            if min(limit, first_version) < 0:
                raise ValueError(f"line {number}: invalid policy")

            source = sources.setdefault(name, Source(limit, first_version))
            source.limit, source.first_version = limit, first_version
            continue

        if name not in sources:
            return f"missing: policy for {name}"

        source = sources[name]
        match kind, values:
            case "request", [
                connection,
                stream,
                version,
                "present" | "absent" as status,
            ]:
                answer = source.answer(
                    int(stream), int(version), status == "present"
                )
                pending = Pending(name, int(stream), int(connection), answer)
            case "disconnect", [lost]:
                source.connections = {
                    stream: connection
                    for stream, connection in source.connections.items()
                    if connection != int(lost)
                }
            case "close", [stream] if int(stream) in source.connections:
                del source.connections[int(stream)]
            case _:
                raise ValueError(f"line {number}: invalid event")

    if pending is not None:
        return f"missing: reply for {pending.source}/{pending.stream}"
    return "pass"


if __name__ == "__main__":
    print(replay(Path(sys.argv[1]).read_text(encoding="utf-8").splitlines()))
