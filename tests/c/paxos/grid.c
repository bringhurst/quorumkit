#include <assert.h>
#include <stdio.h>

#include "quorumkit/paxos.h"

// Which pairs of phases work on three peers? The seven nonempty
// subsets of ABC fit in a seven-bit table. Try every pair of tables.
static size_t unpack(unsigned table, uint64_t masks[7]) {
  size_t count = 0;
  for (unsigned set = 1; set <= 7; ++set) {
    if (table & (1u << (set - 1))) {
      masks[count++] = set;
    }
  }
  return count;
}

static bool minimal(const uint64_t* sets, size_t count) {
  for (size_t i = 0; i < count; ++i) {
    for (size_t j = 0; j < i; ++j) {
      if ((sets[i] | sets[j]) == sets[i]) {
        return false;
      }
    }
  }
  return count > 0;
}

static bool enough(const uint64_t* sets, size_t count, uint64_t present) {
  for (size_t i = 0; i < count; ++i) {
    if ((sets[i] & present) == sets[i]) {
      return true;
    }
  }
  return false;
}

static void three_doors(void) {
  size_t legal = 0;
  for (unsigned rows = 0; rows < 128; ++rows) {
    uint64_t prepares[7];
    const size_t first = unpack(rows, prepares);
    for (unsigned columns = 0; columns < 128; ++columns) {
      uint64_t accepts[7];
      const size_t second = unpack(columns, accepts);
      bool valid = minimal(prepares, first) && minimal(accepts, second);

      // Could a prepare finish in one room and an accept in the other?
      for (unsigned room = 0; room < 8; ++room) {
        if (enough(prepares, first, room) && enough(accepts, second, 7 ^ room)) {
          valid = false;
        }
      }

      quorumkit_paxos_families* group = quorumkit_paxos_families_create(3, prepares, first, accepts, second);
      assert((group != NULL) == valid);
      if (group) {
        ++legal;
        for (unsigned up = 0; up < 8; ++up) {
          assert(quorumkit_paxos_families_prepared(group, up) == enough(prepares, first, up));
          assert(quorumkit_paxos_families_learned(group, up) == enough(accepts, second, up));
        }
      }
      quorumkit_paxos_families_destroy(group);
    }
  }
  assert(legal == 129);
  printf("three doors: %zu legal pairs of 16384\n", legal);
}

static quorumkit_paxos_families* open_grid(void) {
  uint64_t floors[] = {7, 56};
  uint64_t pairs[] = {9, 18, 36};
  quorumkit_paxos_families* grid = quorumkit_paxos_families_create(6, floors, 2, pairs, 3);
  assert(grid);
  return grid;
}

static void drawing(void) {
  quorumkit_paxos_families* grid = open_grid();
  size_t prepare = 0;
  size_t accept = 0;
  size_t both = 0;
  for (unsigned up = 0; up < 64; ++up) {
    const bool a = up & 1, b = up & 2, c = up & 4;
    const bool d = up & 8, e = up & 16, f = up & 32;
    const bool floor = (a && b && c) || (d && e && f);
    const bool pair = (a && d) || (b && e) || (c && f);
    assert(quorumkit_paxos_families_prepared(grid, up) == floor);
    assert(quorumkit_paxos_families_learned(grid, up) == pair);
    prepare += floor;
    accept += pair;
    both += floor && pair;
  }
  assert(prepare == 15 && accept == 37 && both == 13);
  printf("six doors: prepare=%zu accept=%zu both=%zu\n", prepare, accept, both);

  // B and E chose Alice. Only E can report that vote on the lower floor.
  quorumkit_paxos_promise replies[] = {{3, 5, 0}, {4, 5, 1}, {5, 5, 0}, {0, 5, 3}};
  uint64_t source = 42;
  assert(!quorumkit_paxos_families_select(grid, 5, replies, 2, &source));
  assert(source == 42);
  assert(quorumkit_paxos_families_select(grid, 5, replies, 3, &source) && source == 4);
  assert(quorumkit_paxos_families_select(grid, 5, replies, 4, &source) && source == 0);
  replies[1].accepted_ballot = 0;
  assert(quorumkit_paxos_families_select(grid, 5, replies, 3, &source) && source == 6);

  replies[3].peer = 4;
  assert(!quorumkit_paxos_families_select(grid, 5, replies, 4, &source));
  replies[3].peer = 6;
  assert(!quorumkit_paxos_families_select(grid, 5, replies, 4, &source));
  replies[3].peer = 0;
  replies[3].ballot = 4;
  assert(!quorumkit_paxos_families_select(grid, 5, replies, 4, &source));
  replies[3].ballot = 5;
  replies[3].accepted_ballot = 5;
  assert(!quorumkit_paxos_families_select(grid, 5, replies, 4, &source));
  assert(!quorumkit_paxos_families_select(grid, 5, replies, SIZE_MAX, &source));
  assert(!quorumkit_paxos_families_select(grid, 5, NULL, 3, &source));
  assert(!quorumkit_paxos_families_select(grid, 5, replies, 3, NULL));
  assert(source == 6);
  quorumkit_paxos_families_destroy(grid);
}

static void limits(void) {
  const uint64_t last = UINT64_C(1) << 63;
  const uint64_t all = UINT64_MAX;
  const uint64_t bad[] = {0, 1, 1};
  assert(!quorumkit_paxos_families_create(65, &all, 1, &last, 1));
  assert(!quorumkit_paxos_families_create(63, &last, 1, &last, 1));
  assert(!quorumkit_paxos_families_create(2, bad, 1, bad + 1, 1));
  assert(!quorumkit_paxos_families_create(2, bad + 1, 2, bad + 1, 1));
  assert(!quorumkit_paxos_families_create(64, NULL, 1, &last, 1));
  assert(!quorumkit_paxos_families_create(64, &last, 1, NULL, 1));
  assert(!quorumkit_paxos_families_create(64, &last, 65, &all, 1));
  assert(!quorumkit_paxos_families_create(64, &all, 1, &last, SIZE_MAX));
  assert(!quorumkit_paxos_families_learned(NULL, all));
  assert(!quorumkit_paxos_families_prepared(NULL, all));

  uint64_t peers[64];
  for (size_t i = 0; i < 64; ++i) {
    peers[i] = UINT64_C(1) << i;
  }
  quorumkit_paxos_families* grid = quorumkit_paxos_families_create(64, peers, 64, &all, 1);
  assert(grid);
  assert(quorumkit_paxos_families_prepared(grid, last));
  assert(!quorumkit_paxos_families_learned(grid, all ^ last));
  assert(quorumkit_paxos_families_learned(grid, all));

  const quorumkit_paxos_promise reply = {63, UINT64_MAX, UINT64_MAX - 1};
  uint64_t source;
  assert(quorumkit_paxos_families_select(grid, UINT64_MAX, &reply, 1, &source) && source == 63);
  quorumkit_paxos_families_destroy(grid);
}

int main(void) {
  three_doors();
  drawing();
  limits();
  return 0;
}
