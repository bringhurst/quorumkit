"""Time the same file lookups as benchmarks/sharding.cpp."""

from time import perf_counter_ns

from quorumkit.sharding import Range, Ring, Row


def measure(count: int) -> None:
    rows = [Row(Range.partition(count, i), i + 1, 1) for i in range(count)]

    # An odd stride visits every slot once. The top 16 bits give the slot.
    queries = []
    for i in range(65536):
        slot = (i * 40503) % 65536
        queries.append(((slot << 48) | i, 1 + slot // (65536 // count)))

    with Ring(rows) as ring:
        # Warm up the index before collecting five wall clock samples.
        for step in range(7):
            start = perf_counter_ns()
            for key, group in queries:
                hit = ring.lookup(key)
                if hit is None or hit.group != group:
                    raise RuntimeError(f"Expected group {group} for key {key}")

            ns = (perf_counter_ns() - start) / len(queries)
            if step >= 2:
                print(f"Python {count} {ns:.2f} ns/lookup")


if __name__ == "__main__":
    for size in (16, 256, 65536):
        measure(size)
