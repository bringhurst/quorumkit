"""Did both offices see the same correction on file 1042?"""

from quorumkit.history import Agreement, Conflict, Reading, check_log

north = Reading(7, 10, (b"Dave", b"Steve"))


def compare(south: Reading) -> None:
    result = check_log(north, south)
    if isinstance(result, Agreement):
        print(f"Matching records: {result.length}")
    elif isinstance(result, Conflict):
        print(f"Conflict at offset {result.offset}")
    else:
        print(f"Missing records: {result.length}")


compare(Reading(7, 20, (b"Dave",)))
compare(Reading(7, 20, (b"Dave", b"Shirley")))

# Bob's first record now lives in the archive.
compare(Reading(7, 20, (b"Shirley",), base=1))
compare(Reading(7, 20, (b"Shirley",), base=1, prior=(b"Dave",)))
