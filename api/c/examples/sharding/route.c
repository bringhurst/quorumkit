// Can Alice send the correction for file 1042 to group 9?
#include <inttypes.h>
#include <stdio.h>

#include "quorumkit/sharding.h"

int main(void) {
  const quorumkit_row rows[] = {{{0, 1042}, 5, 1}, {{1042, 1046}, 7, 2}, {{1046, 0}, 9, 2}};

  // The cache has only the last row. Fetch the map on a miss.
  quorumkit_ring* cache;
  if (quorumkit_ring_create(&rows[2], 1, false, &cache) != QUORUMKIT_RING_OK) {
    return 1;
  }

  puts(quorumkit_ring_lookup(cache, 1042) ? "Cache hit" : "Cache miss");
  quorumkit_ring_destroy(cache);

  quorumkit_ring* map;
  if (quorumkit_ring_create(rows, 3, true, &map) != QUORUMKIT_RING_OK) {
    return 1;
  }

  // The lookup borrows one row. The range query copies at most three.
  const quorumkit_row* owner = quorumkit_ring_lookup(map, 1042);
  printf("File 1042: group %" PRIu64 "\n", owner->group);

  quorumkit_row hits[3];
  const size_t count = quorumkit_ring_overlaps(map, (quorumkit_range){1042, 1047}, hits, 3);
  quorumkit_ring_destroy(map);

  for (size_t i = 0; i < count; ++i) {
    printf("Contact group %" PRIu64 "\n", hits[i].group);
  }
}
