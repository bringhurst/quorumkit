"""Which late message can remove D after the address change?"""

import unittest

from search import ROOT, compare, explore, run

EXAMPLE = ROOT / "lean/examples/segmented-log/Returning.lean"
EVENTS = ("arrival", "inventory", "delete", "delete", "restart", "exchange")


def choices(pending):
    for event in dict.fromkeys(pending):
        if event == "exchange" and "restart" in pending:
            continue

        rest = list(pending)
        rest.remove(event)
        yield event, tuple(rest)


def expected(events, by_address):
    # C's old view ends with the first full exchange after restart.
    old = "restart" in events and "exchange" not in events
    copies = [11, 20, 30]
    if by_address and "delete" in events:
        copies.remove(11)

    saved = ", ".join(f"{copy}:[41, 42]" for copy in copies)
    return f"old arrival: {str(old).lower()}, old inventory: false, copies: {saved}"


class ReturningTest(unittest.TestCase):
    def test_late_messages(self):
        search = explore(EVENTS, choices)
        print(f"returning: {search}")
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
            self.assertEqual(failures[0], "address delete")


if __name__ == "__main__":
    unittest.main()
