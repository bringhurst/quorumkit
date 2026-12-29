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

// Split across zero and move a child before trying the original merge.
static void split_and_merge(void) {
  const quorumkit_row rows[] = {{{UINT64_MAX - 3, 4}, 7, 2}, {{4, 10}, 8, 1}};
  const quorumkit_row left = {{UINT64_MAX - 3, 0}, 9, 3};
  const quorumkit_row right = {{0, 4}, 10, 4};
  const quorumkit_row parent = {rows[0].range, 11, 6};
  quorumkit_ring* cache;
  assert(quorumkit_ring_create(rows, 2, false, &cache) == QUORUMKIT_RING_OK);

  quorumkit_ring* split;
  assert(quorumkit_ring_split(cache, rows[0], left, right, &split) == QUORUMKIT_RING_OK);
  assert(quorumkit_ring_lookup(cache, 0)->group == 7);
  assert(quorumkit_ring_lookup(split, UINT64_MAX)->group == 9);
  assert(quorumkit_ring_lookup(split, 0)->group == 10);
  assert(quorumkit_ring_lookup(split, 4)->group == 8);
  assert(!quorumkit_ring_lookup(split, 10));

  quorumkit_ring* result = cache;
  assert(quorumkit_ring_split(split, rows[0], left, right, &result) == QUORUMKIT_RING_INVALID && !result);
  assert(quorumkit_ring_split(cache, rows[0], left, right, NULL) == QUORUMKIT_RING_INVALID);
  assert(quorumkit_ring_merge(split, left, right, parent, NULL) == QUORUMKIT_RING_INVALID);
  assert(quorumkit_ring_merge(split, right, left, parent, &result) == QUORUMKIT_RING_INVALID && !result);
  assert(quorumkit_ring_merge(split, left, left, parent, &result) == QUORUMKIT_RING_INVALID && !result);

  // Reject a stale epoch on either side and a cut one key too far.
  quorumkit_row a = left;
  quorumkit_row b = right;
  a.generation = b.generation = 2;
  assert(quorumkit_ring_split(cache, rows[0], a, right, &result) == QUORUMKIT_RING_INVALID && !result);
  assert(quorumkit_ring_split(cache, rows[0], left, b, &result) == QUORUMKIT_RING_INVALID && !result);
  a = left;
  b = right;
  a.range.stop = b.range.start = 1;
  assert(quorumkit_ring_split(cache, rows[0], a, b, &result) == QUORUMKIT_RING_INVALID && !result);
  assert(quorumkit_ring_split(cache, rows[0], a, right, &result) == QUORUMKIT_RING_INVALID && !result);
  quorumkit_ring_destroy(cache);

  quorumkit_row stale = parent;
  stale.generation = right.generation;
  assert(quorumkit_ring_merge(split, left, right, stale, &result) == QUORUMKIT_RING_INVALID && !result);

  quorumkit_ring* moved;
  assert(quorumkit_ring_reassign(split, right, 8, 5, &moved) == QUORUMKIT_RING_OK);
  assert(quorumkit_ring_merge(moved, left, right, parent, &result) == QUORUMKIT_RING_INVALID && !result);
  const quorumkit_row current = *quorumkit_ring_lookup(moved, 0);
  assert(quorumkit_ring_merge(moved, left, current, parent, &result) == QUORUMKIT_RING_OK);
  quorumkit_ring_destroy(moved);
  quorumkit_ring_destroy(split);

  assert(quorumkit_ring_lookup(result, 0)->generation == 6);
  assert(quorumkit_ring_lookup(result, UINT64_MAX)->group == 11);
  assert(quorumkit_ring_lookup(result, 4)->group == 8);
  assert(!quorumkit_ring_lookup(result, 10));
  assert(!quorumkit_row_allows(parent, 1, false, 0, (quorumkit_route){8, 5, 1}));
  quorumkit_ring_destroy(result);
}

int main(void) {
  split_and_merge();
  reassignment();
  pairs();
  lookup();
  boundary();
  return 0;
}
