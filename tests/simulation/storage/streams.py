"""Check the shop's repair decisions at the time of admission.

Start with empty sources. Stream numbers belong to one source and one
recording generation. A disconnect closes all streams on that connection.
The source records each request and answer together in admission order.
"""

import sys
from dataclasses import dataclass, field
from pathlib import Path


@dataclass
class Source:
    limit: int
    first_version: int
    connections: dict[int, int] = field(default_factory=dict)

    def answer(self, stream, version, present):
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


def replay(lines):
    sources = {}
    pending = None

    for number, line in enumerate(lines, 1):
        fields = line.split()
        if fields == ["gap"]:
            return f"missing: line {number}"
        if len(fields) < 2:
            raise ValueError(f"line {number}: expected event and source")

        kind, name, *values = fields
        if pending is not None:
            owner, stream_id, connection, expected = pending
            if kind not in ("accept", "busy", "missing", "duplicate"):
                return f"missing: reply for {owner}/{stream_id}"
            if name != owner or values != [str(stream_id)]:
                raise ValueError(f"line {number}: wrong reply")
            if kind != expected:
                return f"line {number}: {name}/{stream_id} got {kind}, expected {expected}"
            if kind == "accept":
                sources[name].connections[stream_id] = connection
            pending = None
            continue

        if kind == "policy":
            limit, version = map(int, values)
            if min(limit, version) < 0:
                raise ValueError(f"line {number}: invalid policy")
            source = sources.setdefault(name, Source(limit, version))
            source.limit, source.first_version = limit, version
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
                pending = name, int(stream), int(connection), answer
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
        return f"missing: reply for {pending[0]}/{pending[1]}"
    return "pass"


if __name__ == "__main__":
    print(replay(Path(sys.argv[1]).read_text(encoding="utf-8").splitlines()))
