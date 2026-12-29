"""Which late message can remove D after the address change?"""

from collections.abc import Iterator

from search import ROOT, Route, compare, explore, run

EXAMPLE = ROOT / "lean/examples/segmented-log/Returning.lean"
EVENTS: Route = (
    "arrival",
    "inventory",
    "delete",
    "delete",
    "restart",
    "exchange",
)


def choices(pending: Route) -> Iterator[tuple[str, Route]]:
    for event in dict.fromkeys(pending):
        if event == "exchange" and "restart" in pending:
            continue

        rest = list(pending)
        rest.remove(event)
        yield event, tuple(rest)


def expected(events: Route, by_address: bool) -> str:
    # C's old view ends with the first full exchange after restart.
    old = "restart" in events and "exchange" not in events
    copies = [11, 20, 30]
    if by_address and "delete" in events:
        copies.remove(11)

    saved = ", ".join(f"{copy}:[41, 42]" for copy in copies)
    return f"old arrival: {str(old).lower()}, old inventory: false, copies: {saved}"


def test_late_messages() -> None:
    search = explore(EVENTS, choices)
    print(f"returning: {search.summary()}")
    good = [expected(path, False) for path in search.paths]

    for mode in ("id", "address"):
        requests = [" ".join((mode, *path)) for path in search.paths]
        actual = run(EXAMPLE, requests, "--replay")
        if mode == "id":
            compare(good, actual)
            continue

        compare([expected(path, True) for path in search.paths], actual)
        failures = [
            request
            for request, want, got in zip(requests, good, actual, strict=True)
            if want != got
        ]
        assert failures[0] == "address delete"
