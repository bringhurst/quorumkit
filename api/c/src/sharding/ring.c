// Build a read-only index sorted by exclusive end. Lean decides membership.
#include <stdlib.h>
#include <string.h>

#include "quorumkit/runtime.h"
#include "quorumkit/sharding.h"

// The word operations compile to scalar arithmetic. The partition cuts
// use Lean naturals to hold the last cut before wrapping it back to zero.
uint8_t quorumkit_lean_ring_contains(uint64_t, uint64_t, uint64_t);
uint8_t quorumkit_lean_ring_allows(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint8_t, uint64_t, uint64_t,
                                   uint64_t, uint64_t);
uint8_t quorumkit_lean_ring_reassign(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                     uint64_t);
uint8_t quorumkit_lean_ring_overlaps(uint64_t, uint64_t, uint64_t, uint64_t);
uint8_t quorumkit_lean_ring_within(uint64_t, uint64_t, uint64_t, uint64_t);
uint8_t quorumkit_lean_ring_split(uint64_t, uint64_t, uint64_t);
uint8_t quorumkit_lean_ring_join(uint64_t, uint64_t, uint64_t, uint64_t);
uint64_t quorumkit_lean_ring_width(uint64_t, uint64_t);
uint64_t quorumkit_lean_ring_cut(uint64_t, uint8_t, uint64_t, uint8_t);

bool quorumkit_range_contains(quorumkit_range range, uint64_t key) {
  return quorumkit_lean_ring_contains(range.start, range.stop, key);
}

bool quorumkit_range_overlaps(quorumkit_range range, quorumkit_range other) {
  return quorumkit_lean_ring_overlaps(range.start, range.stop, other.start, other.stop);
}

bool quorumkit_range_within(quorumkit_range range, quorumkit_range outer) {
  return quorumkit_lean_ring_within(range.start, range.stop, outer.start, outer.stop);
}

quorumkit_range_count quorumkit_range_width(quorumkit_range range) {
  return (quorumkit_range_count){quorumkit_lean_ring_width(range.start, range.stop), range.start == range.stop};
}

bool quorumkit_range_split(quorumkit_range range, uint64_t cut, quorumkit_range children[2]) {
  if (!children || !quorumkit_lean_ring_split(range.start, range.stop, cut)) {
    return false;
  }

  children[0] = (quorumkit_range){range.start, cut};
  children[1] = (quorumkit_range){cut, range.stop};
  return true;
}

bool quorumkit_range_join(quorumkit_range first, quorumkit_range second, quorumkit_range* joined) {
  if (!joined || !quorumkit_lean_ring_join(first.start, first.stop, second.start, second.stop)) {
    return false;
  }

  *joined = (quorumkit_range){first.start, second.stop};
  return true;
}

quorumkit_ring_status quorumkit_range_partition(quorumkit_range_count count, uint64_t index, quorumkit_range* row) {
  if (!row || (count.full ? count.low != 0 : index >= count.low)) {
    return QUORUMKIT_RING_INVALID;
  }

  if (!quorumkit_initialize()) {
    return QUORUMKIT_RING_UNAVAILABLE;
  }

  row->start = quorumkit_lean_ring_cut(count.low, count.full, index, false);
  row->stop = quorumkit_lean_ring_cut(count.low, count.full, index, true);
  return QUORUMKIT_RING_OK;
}

bool quorumkit_row_allows(quorumkit_row current, uint64_t term, bool retired, uint64_t key, quorumkit_route request) {
  return quorumkit_lean_ring_allows(current.range.start, current.range.stop, current.group, current.generation, term,
                                    retired, key, request.group, request.generation, request.term);
}

struct quorumkit_ring {
  size_t count;
  quorumkit_row rows[];
};

// Subtraction would lose the order at the unsigned boundary.
static int compare_stop(const void* a, const void* b) {
  const quorumkit_row* left = a;
  const quorumkit_row* right = b;
  return (left->range.stop > right->range.stop) - (left->range.stop < right->range.stop);
}

static bool valid(const quorumkit_ring* ring, bool complete) {
  if (ring->count == 0) {
    return !complete;
  }

  uint64_t previous = ring->rows[ring->count - 1].range.stop;
  for (size_t i = 0; i < ring->count; ++i) {
    const quorumkit_range row = ring->rows[i].range;

    // Each row must fit between two consecutive ends. Equal ends can
    // describe a whole turn only when there is a single row.
    if (ring->count > 1 && previous == row.stop) {
      return false;
    }

    const quorumkit_range slot = {previous, row.stop};
    if (complete ? row.start != previous : !quorumkit_range_contains(slot, row.start)) {
      return false;
    }

    previous = row.stop;
  }

  return true;
}

quorumkit_ring_status quorumkit_ring_create(const quorumkit_row* rows, size_t count, bool require_complete,
                                            quorumkit_ring** out) {
  if (!out) {
    return QUORUMKIT_RING_INVALID;
  }

  *out = NULL;
  if ((!rows && count) || count > (SIZE_MAX - sizeof(quorumkit_ring)) / sizeof(*rows)) {
    return QUORUMKIT_RING_INVALID;
  }

  quorumkit_ring* ring = malloc(sizeof(*ring) + count * sizeof(*rows));
  if (!ring) {
    return QUORUMKIT_RING_NO_MEMORY;
  }

  ring->count = count;
  if (count) {
    memcpy(ring->rows, rows, count * sizeof(*rows));
    qsort(ring->rows, count, sizeof(*rows), compare_stop);
  }

  if (!valid(ring, require_complete)) {
    free(ring);
    return QUORUMKIT_RING_INVALID;
  }

  *out = ring;
  return QUORUMKIT_RING_OK;
}

void quorumkit_ring_destroy(quorumkit_ring* ring) { free(ring); }

const quorumkit_row* quorumkit_ring_lookup(const quorumkit_ring* ring, uint64_t key) {
  if (!ring || !ring->count) {
    return NULL;
  }

  // Find the first end strictly past key. A key above the last end can
  // belong to the first row. A gap leaves us with no match in either case.
  size_t first = 0;
  size_t last = ring->count;
  while (first < last) {
    const size_t mid = first + (last - first) / 2;
    if (ring->rows[mid].range.stop <= key) {
      first = mid + 1;
    } else {
      last = mid;
    }
  }

  const quorumkit_row* row = &ring->rows[first == ring->count ? 0 : first];
  return quorumkit_range_contains(row->range, key) ? row : NULL;
}

quorumkit_ring_status quorumkit_ring_reassign(const quorumkit_ring* ring, quorumkit_row expected, uint64_t group,
                                              uint64_t generation, quorumkit_ring** out) {
  if (!out) {
    return QUORUMKIT_RING_INVALID;
  }

  *out = NULL;
  const quorumkit_row* owner = quorumkit_ring_lookup(ring, expected.range.start);
  if (!owner || !quorumkit_lean_ring_reassign(owner->range.start, owner->range.stop, owner->group, owner->generation,
                                              expected.range.start, expected.range.stop, expected.group,
                                              expected.generation, generation)) {
    return QUORUMKIT_RING_INVALID;
  }

  // Creation checked the size. Changing the owner leaves both endpoints
  // alone, so the sorted positions and coverage hold for the copy too.
  const size_t bytes = sizeof(*ring) + ring->count * sizeof(*owner);
  quorumkit_ring* copy = malloc(bytes);
  if (!copy) {
    return QUORUMKIT_RING_NO_MEMORY;
  }

  memcpy(copy, ring, bytes);
  copy->rows[owner - ring->rows] = (quorumkit_row){owner->range, group, generation};
  *out = copy;
  return QUORUMKIT_RING_OK;
}

size_t quorumkit_ring_overlaps(const quorumkit_ring* ring, quorumkit_range query, quorumkit_row* hits,
                               size_t capacity) {
  size_t count = 0;
  if (!ring) {
    return 0;
  }

  // Scan once in index order. A query can meet both ends of a wrapping row.
  for (size_t i = 0; i < ring->count; ++i) {
    if (quorumkit_range_overlaps(ring->rows[i].range, query)) {
      if (hits && count < capacity) {
        hits[count] = ring->rows[i];
      }

      ++count;
    }
  }

  return count;
}
