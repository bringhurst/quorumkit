// Check every pair of ranges with endpoints on the same 16 cuts.
#include <assert.h>
#include <stdint.h>

#include "quorumkit/sharding.h"

// Each step represents 2^60 keys. Membership can change only at a cut.
static uint64_t cut(unsigned i) { return (uint64_t)i << 60; }

static unsigned walk(unsigned start, unsigned stop) {
  unsigned mask = 0;
  do {
    mask |= 1u << start;
    start = (start + 1) % 16;
  } while (start != stop);

  return mask;
}

static void pairs(void) {
  for (unsigned i = 0; i < 256; ++i) {
    const quorumkit_range a = {cut(i / 16), cut(i % 16)};
    const unsigned keys = walk(i / 16, i % 16);
    const quorumkit_range_count width = quorumkit_range_width(a);
    assert(width.full == (keys == 0xffff));
    assert(width.low == cut((16 + i % 16 - i / 16) % 16));

    for (unsigned k = 0; k < 16; ++k) {
      const bool hit = (keys & (1u << k)) != 0;
      assert(quorumkit_range_contains(a, cut(k)) == hit);
      assert(quorumkit_range_contains(a, cut(k + 1) - 1) == hit);

      quorumkit_range children[2];
      const bool split = quorumkit_range_split(a, cut(k), children);
      assert(split == (hit && k != i / 16));
      if (split) {
        assert(children[0].start == a.start && children[0].stop == cut(k));
        assert(children[1].start == cut(k) && children[1].stop == a.stop);
      }
    }

    for (unsigned j = 0; j < 256; ++j) {
      const quorumkit_range b = {cut(j / 16), cut(j % 16)};
      const unsigned other = walk(j / 16, j % 16);
      const bool shared = (keys & other) != 0;
      assert(quorumkit_range_overlaps(a, b) == shared);
      assert(quorumkit_range_within(a, b) == ((keys & other) == keys));

      quorumkit_range joined;
      const bool adjacent = quorumkit_range_join(a, b, &joined);
      assert(adjacent == (!shared && a.stop == b.start));
      if (adjacent) {
        assert(joined.start == a.start && joined.stop == b.stop);
      }

      const quorumkit_row rows[] = {{a, 8, 1}, {b, 7, 2}};
      quorumkit_ring* ring;
      assert(quorumkit_ring_create(rows, 2, false, &ring) == (shared ? QUORUMKIT_RING_INVALID : QUORUMKIT_RING_OK));
      assert((ring == NULL) == shared);
      quorumkit_ring_destroy(ring);

      const bool complete = !shared && (keys | other) == 0xffff;
      assert(quorumkit_ring_create(rows, 2, true, &ring) == (complete ? QUORUMKIT_RING_OK : QUORUMKIT_RING_INVALID));
      quorumkit_ring_destroy(ring);
    }
  }
}

static void boundary(void) {
  const quorumkit_range all = {0, 0};
  const quorumkit_range across = {UINT64_MAX, 1};
  assert(quorumkit_range_within(across, all));
  assert(quorumkit_range_width(across).low == 2);
  assert(!quorumkit_range_within(all, across));

  quorumkit_range row;
  assert(quorumkit_range_partition((quorumkit_range_count){0, false}, 0, &row) == QUORUMKIT_RING_INVALID);
  assert(quorumkit_range_partition((quorumkit_range_count){1, true}, 0, &row) == QUORUMKIT_RING_INVALID);
  assert(quorumkit_range_partition((quorumkit_range_count){3, false}, 3, &row) == QUORUMKIT_RING_INVALID);
  assert(quorumkit_range_partition((quorumkit_range_count){3, false}, 0, NULL) == QUORUMKIT_RING_INVALID);

  assert(quorumkit_range_partition((quorumkit_range_count){1, false}, 0, &row) == QUORUMKIT_RING_OK);
  assert(row.start == 0 && row.stop == 0);
  assert(quorumkit_range_partition((quorumkit_range_count){0, true}, UINT64_MAX, &row) == QUORUMKIT_RING_OK);
  assert(row.start == UINT64_MAX && row.stop == 0);
  assert(quorumkit_range_partition((quorumkit_range_count){UINT64_MAX, false}, 0, &row) == QUORUMKIT_RING_OK);
  assert(row.start == 0 && row.stop == 2);
}

static void lookup(void) {
  quorumkit_ring* ring;
  assert(quorumkit_ring_create(NULL, 0, true, &ring) == QUORUMKIT_RING_INVALID);
  assert(quorumkit_ring_create(NULL, 1, false, &ring) == QUORUMKIT_RING_INVALID);
  assert(quorumkit_ring_create(NULL, 0, false, &ring) == QUORUMKIT_RING_OK);
  assert(!quorumkit_ring_lookup(ring, 0));
  quorumkit_ring_destroy(ring);

  quorumkit_row rows[] = {{{0, 4}, 7, 1}, {{4, 8}, 8, 1}, {{8, 0}, 9, 2}};
  assert(quorumkit_ring_create(rows, SIZE_MAX, false, &ring) == QUORUMKIT_RING_INVALID);
  assert(quorumkit_ring_create(rows, 3, true, &ring) == QUORUMKIT_RING_OK);
  rows[0].group = 99;
  assert(quorumkit_ring_lookup(ring, 0)->group == 7);
  assert(quorumkit_ring_lookup(ring, 4)->group == 8);
  assert(quorumkit_ring_lookup(ring, UINT64_MAX)->generation == 2);

  const quorumkit_range query = {6, 10};
  quorumkit_row hits[2] = {0};
  assert(quorumkit_ring_overlaps(ring, query, NULL, 0) == 2);
  assert(quorumkit_ring_overlaps(ring, query, hits, 1) == 2);
  assert(hits[0].group == 9 && hits[1].group == 0);
  assert(quorumkit_ring_overlaps(ring, query, hits, 2) == 2);
  assert(hits[1].group == 8);
  quorumkit_ring_destroy(ring);

  rows[1].range = (quorumkit_range){8, 12};
  assert(quorumkit_ring_create(rows, 2, false, &ring) == QUORUMKIT_RING_OK);
  assert(!quorumkit_ring_lookup(ring, 6));
  assert(quorumkit_ring_overlaps(ring, (quorumkit_range){10, 0}, hits, 2) == 1);
  assert(hits[0].range.start == 8 && hits[0].range.stop == 12);
  quorumkit_ring_destroy(ring);
}

// A delayed packet from term 90 reaches a new owner at term one.
static void reassignment(void) {
  const quorumkit_row rows[] = {{{0, 1042}, 5, 1}, {{1042, 1046}, 7, 2}, {{1046, 0}, 9, 2}};
  quorumkit_ring* before;
  assert(quorumkit_ring_create(rows, 3, true, &before) == QUORUMKIT_RING_OK);
  const quorumkit_route old = {7, 2, 90};
  assert(quorumkit_row_allows(rows[1], 90, false, 1042, old));
  assert(!quorumkit_row_allows(rows[1], 90, true, 1042, old));

  quorumkit_ring* after;
  assert(quorumkit_ring_reassign(before, rows[1], 9, 3, &after) == QUORUMKIT_RING_OK);
  assert(quorumkit_ring_lookup(before, 1042)->group == 7);
  quorumkit_ring_destroy(before);

  const quorumkit_row* current = quorumkit_ring_lookup(after, 1042);
  const quorumkit_route now = {9, 3, 1};
  assert(current->group == 9 && current->generation == 3);
  assert(quorumkit_row_allows(*current, 1, false, 1042, now));
  assert(!quorumkit_row_allows(*current, 1, false, 1042, old));
  assert(!quorumkit_row_allows(*current, 1, false, 1042, (quorumkit_route){7, 3, 1}));
  assert(!quorumkit_row_allows(*current, 1, false, 1042, (quorumkit_route){9, 2, 1}));
  assert(!quorumkit_row_allows(*current, 2, false, 1042, now));

  // The same group owns the neighboring range under a different epoch.
  assert(!quorumkit_row_allows(*current, 1, false, 1046, now));
  assert(quorumkit_ring_lookup(after, 1046)->generation == 2);
  assert(quorumkit_ring_lookup(after, 1041)->group == 5);

  quorumkit_ring* result = after;
  assert(quorumkit_ring_reassign(after, rows[1], 7, 4, &result) == QUORUMKIT_RING_INVALID && !result);
  assert(quorumkit_ring_reassign(after, *current, 7, 3, &result) == QUORUMKIT_RING_INVALID && !result);
  assert(quorumkit_ring_reassign(after, *current, 7, 1, &result) == QUORUMKIT_RING_INVALID && !result);
  assert(quorumkit_ring_reassign(after, *current, 7, 4, NULL) == QUORUMKIT_RING_INVALID);

  quorumkit_row partial = *current;
  partial.range.start++;
  assert(quorumkit_ring_reassign(after, partial, 7, 4, &result) == QUORUMKIT_RING_INVALID && !result);
  partial = *current;
  partial.range.stop--;
  assert(quorumkit_ring_reassign(after, partial, 7, 4, &result) == QUORUMKIT_RING_INVALID && !result);
  quorumkit_ring_destroy(after);

  // Gaps survive copying. Even the last epoch must never wrap to zero.
  assert(quorumkit_ring_create(rows, 1, false, &before) == QUORUMKIT_RING_OK);
  assert(quorumkit_ring_reassign(before, rows[1], 9, 3, &after) == QUORUMKIT_RING_INVALID && !after);
  assert(quorumkit_ring_reassign(before, rows[0], 5, UINT64_MAX, &after) == QUORUMKIT_RING_OK);
  assert(!quorumkit_ring_lookup(after, 1042));
  current = quorumkit_ring_lookup(after, 0);
  assert(quorumkit_ring_reassign(after, *current, 9, 0, &result) == QUORUMKIT_RING_INVALID && !result);
  quorumkit_ring_destroy(before);
  quorumkit_ring_destroy(after);
}

int main(void) {
  reassignment();
  pairs();
  lookup();
  boundary();
  return 0;
}
