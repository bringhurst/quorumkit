"""Can Alice send the correction for file 1042 to group 9?"""

from quorumkit.sharding import Range, Ring, Row

rows = [
    Row(Range(0, 1042), 5, 1),
    Row(Range(1042, 1046), 7, 2),
    Row(Range(1046, 0), 9, 2),
]

# The cache has only the last row. Fetch the map on a miss.
with Ring(rows[-1:], require_complete=False) as cache:
    print("Cache miss" if cache.lookup(1042) is None else "Cache hit")

with Ring(rows) as index:
    owner = index.lookup(1042)
    assert owner is not None
    print(f"File 1042: group {owner.group}")

    for hit in index.overlaps(Range(1042, 1047)):
        print(f"Contact group {hit.group}")
