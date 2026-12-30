"""Did the Registry charge Bob twice?

Read a trace from an empty book. A second reply can repeat the same
saved result. Each request can have only one result. Only committed changes to
write authority enter the owner table. Routing hints stay off this tape.
"""

import sys
from collections.abc import Iterable
from pathlib import Path


def number(field: str) -> int:
    if not field.isascii() or not field.isdecimal():
        raise ValueError(f"expected a natural number, got {field!r}")

    return int(field)


class History:
    """Check each prefix using inputs, decisions, durable charges and replies."""

    def __init__(self, size: int):
        if size == 0:
            raise ValueError("empty keyspace")

        self.size = size
        self.now = 0
        self.owners: dict[int, tuple[str, int]] = {}
        self.retired: dict[int, int] = {}
        self.requests: dict[int, tuple[int, bytes]] = {}
        self.records: dict[tuple[int, int], int] = {}
        self.charges: dict[int, tuple[int, int]] = {}
        self.issued: dict[int, tuple[int, int]] = {}
        self.replies = 0

    def key(self, field: str) -> int:
        key = number(field)
        if key >= self.size:
            raise ValueError("key outside the ring")

        return key

    def step(self, line: str) -> None:
        time, *event = line.split()
        if number(time) < self.now:
            raise ValueError("time went backwards")

        self.now = number(time)
        match event:
            case ["own", key, group, generation]:
                token = self.key(key)
                if token in self.owners:
                    raise ValueError("two owners")
                if number(generation) <= self.retired.get(token, -1):
                    raise ValueError("retired generation")

                self.owners[token] = group, number(generation)

            case ["retire", key, group, generation]:
                token = self.key(key)
                if self.owners.get(token) != (group, number(generation)):
                    raise ValueError("wrong retirement")

                self.retired[token] = number(generation)
                del self.owners[token]

            case ["request", request, key, value]:
                charge = self.key(key), bytes.fromhex(value)
                if self.requests.setdefault(number(request), charge) != charge:
                    raise ValueError("request number reused")

            case [
                "record",
                request,
                key,
                value,
                group,
                generation,
                path,
                offset,
            ]:
                token = self.key(key)
                if self.owners.get(token) != (group, number(generation)):
                    raise ValueError("write without authority")
                if self.requests.get(number(request)) != (
                    token,
                    bytes.fromhex(value),
                ):
                    raise ValueError("wrong charge")

                position = number(path), number(offset)
                if position in self.records:
                    raise ValueError("position reused")
                if number(request) in self.charges:
                    raise ValueError("second charge")

                self.records[position] = number(request)
                self.charges[number(request)] = position

            case ["issue", request, path, offset]:
                position = number(path), number(offset)
                if self.charges.get(number(request)) != position:
                    raise ValueError("result without a matching charge")
                if number(request) in self.issued:
                    raise ValueError("result saved twice")

                self.issued[number(request)] = position

            case ["reply", request, path, offset]:
                if self.issued.get(number(request)) != (
                    number(path),
                    number(offset),
                ):
                    raise ValueError("reply has no matching result")

                self.replies += 1

            case _:
                raise ValueError("unknown event")


def check(lines: Iterable[str]) -> History:
    stream = iter(lines)
    match next(stream, "").split():
        case ["fees1", size]:
            history = History(number(size))
        case _:
            raise ValueError("expected fees1 and the ring size")

    for index, line in enumerate(stream, 2):
        try:
            history.step(line)
        except ValueError as error:
            raise ValueError(
                f"line {index}: {error}: {line.rstrip()}"
            ) from error

    return history


if __name__ == "__main__":
    with Path(sys.argv[1]).open(encoding="ascii") as source:
        book = check(source)

    print(
        f"{len(book.records)} charges, {len(book.issued)} saved results, "
        f"{book.replies} replies"
    )
