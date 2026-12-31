// Route unsigned keys on a ring of 2^64 positions.
#ifndef QUORUMKIT_SHARDING_H_
#define QUORUMKIT_SHARDING_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Walk clockwise from start up to stop. Equal endpoints cover the ring.
typedef struct {
  uint64_t start;
  uint64_t stop;
} quorumkit_range;

// A count of 2^64 has low = 0 and full = true.
typedef struct {
  uint64_t low;
  bool full;
} quorumkit_range_count;

typedef struct {
  quorumkit_range range;
  uint64_t group;
  uint64_t generation;
} quorumkit_row;

// A request names the assignment epoch for its key and the term of the
// target group. A new group can start at term one after a reassignment.
typedef struct {
  uint64_t group;
  uint64_t generation;
  uint64_t term;
} quorumkit_route;

// Check each key against the receiver's current committed assignment,
// local term and saved stop. The host must serialize this check with writes.
bool quorumkit_row_allows(quorumkit_row current, uint64_t term, bool retired, uint64_t key, quorumkit_route request);

typedef enum {
  QUORUMKIT_RING_OK,
  QUORUMKIT_RING_INVALID,
  QUORUMKIT_RING_NO_MEMORY,
  QUORUMKIT_RING_UNAVAILABLE
} quorumkit_ring_status;

// Test one key, any shared key or inclusion of every key in the outer range.
bool quorumkit_range_contains(quorumkit_range range, uint64_t key);
bool quorumkit_range_overlaps(quorumkit_range range, quorumkit_range other);
bool quorumkit_range_within(quorumkit_range range, quorumkit_range outer);
quorumkit_range_count quorumkit_range_width(quorumkit_range range);

// Both children must have keys. The second child owns the cut. Join accepts
// two consecutive disjoint ranges. A failed call leaves the output alone.
bool quorumkit_range_split(quorumkit_range range, uint64_t cut, quorumkit_range children[2]);
bool quorumkit_range_join(quorumkit_range first, quorumkit_range second, quorumkit_range* joined);

// Return row index (zero based) of count equal shares, starting at zero.
// Give spare keys to the first rows. Accept 1 through 2^64 shares. Only
// this call needs the Lean runtime. It attaches the calling thread.
quorumkit_ring_status quorumkit_range_partition(quorumkit_range_count count, uint64_t index, quorumkit_range* row);

// An immutable index. Readers may share it until the owner calls destroy.
typedef struct quorumkit_ring quorumkit_ring;

// Copy disjoint rows in any order. A cache may have gaps or no rows.
// Set require_complete for a map that must cover every key. Pass NULL for
// rows only with count zero. On failure *out is NULL.
quorumkit_ring_status quorumkit_ring_create(const quorumkit_row* rows, size_t count, bool require_complete,
                                            quorumkit_ring** out);
void quorumkit_ring_destroy(quorumkit_ring* ring);

// Copy the index and change one assignment. Require the exact old row and
// a later epoch. Preserve the range, the other rows and any gaps. The host
// commits the change and fences the old writer before serving new requests.
// On failure *out is NULL. Destroy the two indexes separately.
quorumkit_ring_status quorumkit_ring_reassign(const quorumkit_ring* ring, quorumkit_row expected, uint64_t group,
                                              uint64_t generation, quorumkit_ring** out);

// Split an exact row into equal clockwise halves or merge two exact
// halves into one row. Give each new row a later epoch than every source.
// Both calls copy the index and preserve gaps. On failure *out is NULL.
// Commit the map and fence all sources before activating the targets.
quorumkit_ring_status quorumkit_ring_split(const quorumkit_ring* ring, quorumkit_row expected, quorumkit_row left,
                                           quorumkit_row right, quorumkit_ring** out);
quorumkit_ring_status quorumkit_ring_merge(const quorumkit_ring* ring, quorumkit_row left, quorumkit_row right,
                                           quorumkit_row parent, quorumkit_ring** out);

// Return the unique row or NULL for a gap. A hit lives until destroy.
const quorumkit_row* quorumkit_ring_lookup(const quorumkit_ring* ring, uint64_t key);

// Return the total number of hits. Copy up to capacity rows in ascending
// order of stop. Pass NULL and zero to count hits without copying.
size_t quorumkit_ring_overlaps(const quorumkit_ring* ring, quorumkit_range query, quorumkit_row* hits, size_t capacity);

#ifdef __cplusplus
}
#endif

#endif
