#include <assert.h>

#include "quorumkit/paxos.h"

// Walk one number at a time. Try every owner at the start of a log,
// across the signed limit and on the last two rows of ballots.
static void ballots(void) {
  for (uint64_t size = 1; size <= 64; ++size) {
    const uint64_t floors[] = {0, 1, size, INT64_MAX, UINT64_MAX - size, UINT64_MAX - 1, UINT64_MAX};
    for (size_t i = 0; i < sizeof floors / sizeof *floors; ++i) {
      const uint64_t floor = floors[i];
      for (uint64_t peer = 0; peer < size; ++peer) {
        uint64_t first = 0;
        for (uint64_t n = floor; n < UINT64_MAX; ++n) {
          if (n % size == peer) {
            first = n + 1;
            break;
          }
        }

        uint64_t next;
        assert(quorumkit_paxos_next_ballot(size, peer, floor, &next));
        assert(next == first);
        if (next != 0) {
          assert(quorumkit_paxos_ballot_owner(size, next) == peer);
          assert(quorumkit_paxos_prepare(floor, next));
        }
      }
    }
  }

  uint64_t next = 7;
  assert(!quorumkit_paxos_next_ballot(0, 0, 1, &next));
  assert(!quorumkit_paxos_next_ballot(65, 0, 1, &next));
  assert(!quorumkit_paxos_next_ballot(3, 3, 1, &next));
  assert(!quorumkit_paxos_next_ballot(3, 0, 1, NULL));
  assert(next == 7);

  assert(quorumkit_paxos_ballot_owner(0, 1) == UINT64_MAX);
  assert(quorumkit_paxos_ballot_owner(65, 1) == UINT64_MAX);
  assert(quorumkit_paxos_ballot_owner(3, 0) == UINT64_MAX);
}

// A and B give Alice the berth. B is the only witness at the second prepare.
// See lean/examples/paxos/Drawing.lean for the same drawing in Lean.
static void takeover(void) {
  const quorumkit_paxos_configuration group = {5, 4, 2};
  assert(quorumkit_paxos_valid(group));
  assert(quorumkit_paxos_prepare(0, 1));
  assert(quorumkit_paxos_check_vote(0, 1, 1, 0, 1, false) == QUORUMKIT_PAXOS_SAVE);
  assert(!quorumkit_paxos_learned(group, 1));
  assert(quorumkit_paxos_learned(group, 3));

  assert(quorumkit_paxos_prepare(1, 2));
  quorumkit_paxos_promise replies[] = {{2, 2, 0}, {1, 2, 1}, {4, 2, 0}, {3, 2, 0}};
  uint64_t source = UINT64_MAX;
  assert(!quorumkit_paxos_select(group, 2, replies, 3, &source));
  assert(source == UINT64_MAX);
  assert(quorumkit_paxos_select(group, 2, replies, 4, &source));
  // The front desk is peer 1 in C and peer 2 in the Lean example.
  assert(source == 1);

  // The same prepare covers a second drawing with no prior winner.
  replies[1].accepted_ballot = 0;
  assert(quorumkit_paxos_select(group, 2, replies, 4, &source));
  assert(source == group.size);
  assert(quorumkit_paxos_check_vote(0, 1, 2, 1, 1, true) == QUORUMKIT_PAXOS_REFUSE);
}

static void delayed_replies(void) {
  const quorumkit_paxos_configuration group = {3, 2, 2};
  quorumkit_paxos_promise replies[] = {{2, 8, 5}, {0, 8, 3}};
  uint64_t source = 0;
  assert(quorumkit_paxos_select(group, 8, replies, 2, &source));
  assert(source == 2);

  replies[1] = (quorumkit_paxos_promise){0, 7, 3};
  assert(!quorumkit_paxos_select(group, 8, replies, 2, &source));
  replies[1] = replies[0];
  assert(!quorumkit_paxos_select(group, 8, replies, 2, &source));
  replies[1] = (quorumkit_paxos_promise){3, 8, 6};
  assert(!quorumkit_paxos_select(group, 8, replies, 2, &source));
  replies[1] = (quorumkit_paxos_promise){0, 8, 8};
  assert(!quorumkit_paxos_select(group, 8, replies, 2, &source));
  assert(source == 2);

  assert(!quorumkit_paxos_learned(group, 9));  // Bit 3 has no peer.
  assert(!quorumkit_paxos_select(group, 8, NULL, 2, &source));
  assert(!quorumkit_paxos_select(group, 8, replies, SIZE_MAX, &source));
  assert(!quorumkit_paxos_select(group, 8, replies, 2, NULL));
}

// A and B have answered. Can a third row change the result? Only C
// can add a vote. Put its reply in each position in the table.
static void check_row(quorumkit_paxos_promise row) {
  const quorumkit_paxos_configuration group = {3, 2, 2};
  const bool valid = row.peer == 2 && row.ballot == 8 && row.accepted_ballot < 8;

  for (size_t pos = 0; pos < 3; ++pos) {
    quorumkit_paxos_promise replies[3];
    replies[pos] = row;
    replies[(pos + 1) % 3] = (quorumkit_paxos_promise){0, 8, 5};
    replies[(pos + 2) % 3] = (quorumkit_paxos_promise){1, 8, 0};

    uint64_t source = UINT64_MAX;
    assert(quorumkit_paxos_select(group, 8, replies, 3, &source) == valid);
    if (!valid) {
      assert(source == UINT64_MAX);
    } else if (row.accepted_ballot == 5) {
      assert(source == 0 || source == 2);
    } else {
      assert(source == (row.accepted_ballot > 5 ? 2 : 0));
    }
  }
}

static void extra_reply(void) {
  const uint64_t peers[] = {0, 1, 2, 3, 63, UINT64_MAX};

  for (size_t i = 0; i < sizeof(peers) / sizeof(peers[0]); ++i) {
    for (uint64_t ballot = 7; ballot <= 9; ++ballot) {
      for (uint64_t prior = 0; prior <= 9; ++prior) {
        check_row((quorumkit_paxos_promise){peers[i], ballot, prior});
      }
    }
  }
}

// Enumerate every subset of five voters for each safe pair of thresholds.
// Every member reports a different ballot, so the last responder in this
// descending list has the oldest vote.
static void all_quorums(void) {
  for (uint64_t prepare = 1; prepare <= 5; ++prepare) {
    for (uint64_t accept = 1; accept <= 5; ++accept) {
      const quorumkit_paxos_configuration group = {5, prepare, accept};
      assert(quorumkit_paxos_valid(group) == (prepare + accept > 5));
      if (prepare + accept <= 5) {
        assert(!quorumkit_paxos_prepare_full(group, prepare));
        continue;
      }

      for (uint64_t set = 0; set < 32; ++set) {
        quorumkit_paxos_promise replies[5];
        size_t count = 0;
        for (unsigned int id = 5; id > 0; --id) {
          if (set & (UINT64_C(1) << (id - 1))) {
            replies[count++] = (quorumkit_paxos_promise){id - 1, 6, id};
          }
        }

        // Close the table on the first quorum. Selection also works
        // with a larger set of distinct promises.
        assert(quorumkit_paxos_prepare_full(group, count) == (count == prepare));

        uint64_t source = UINT64_MAX;
        assert(quorumkit_paxos_select(group, 6, replies, count, &source) == (count >= prepare));
        assert(source == (count >= prepare ? replies[0].peer : UINT64_MAX));
        assert(quorumkit_paxos_learned(group, set) == (count >= accept));
      }
    }
  }
}

// C takes over with cuts from A and B. Check every order, including
// ties. A local checkpoint through the highest cut needs no download.
static void checkpoints(void) {
  uint64_t cuts[64] = {0};
  uint64_t source = 0;
  for (uint64_t a = 0; a <= 4; ++a) {
    cuts[0] = a;
    for (uint64_t b = 0; b <= 4; ++b) {
      cuts[1] = b;
      for (uint64_t here = 0; here <= 4; ++here) {
        assert(quorumkit_paxos_checkpoint_source(here, cuts, 3, &source));
        if (here >= a && here >= b) {
          assert(source == 3);
        } else {
          assert(source == (a >= b ? 0 : 1));
        }
      }
    }
  }

  cuts[63] = INT64_MAX;
  assert(quorumkit_paxos_checkpoint_source(INT64_MAX - 1, cuts, 64, &source) && source == 63);
  assert(quorumkit_paxos_checkpoint_source(INT64_MAX, cuts, 64, &source) && source == 64);

  assert(!quorumkit_paxos_checkpoint_source(UINT64_MAX, cuts, 64, &source));
  assert(!quorumkit_paxos_checkpoint_source(0, cuts, 0, &source));
  assert(!quorumkit_paxos_checkpoint_source(0, cuts, 65, &source));
  assert(!quorumkit_paxos_checkpoint_source(0, NULL, 64, &source));
  assert(!quorumkit_paxos_checkpoint_source(0, cuts, 64, NULL));

  cuts[4] = UINT64_C(1) << 63;
  assert(!quorumkit_paxos_checkpoint_source(0, cuts, 64, &source));
  assert(source == 64);
}

// B votes in slot 9 and loses its reply. Only a matching retry at
// the current promise can reuse that save. A checkpoint closes slot 9.
static void retry(void) {
  assert(quorumkit_paxos_check_vote(1, 9, 0, 0, 0, true) == QUORUMKIT_PAXOS_REFUSE);
  assert(quorumkit_paxos_check_vote(1, 9, 8, 8, 8, false) == QUORUMKIT_PAXOS_REFUSE);
  assert(quorumkit_paxos_check_vote(1, 9, 8, 8, 8, true) == QUORUMKIT_PAXOS_REPLY);
  assert(quorumkit_paxos_check_vote(1, 9, 9, 8, 8, true) == QUORUMKIT_PAXOS_REFUSE);
  assert(quorumkit_paxos_check_vote(1, 9, 9, 8, 9, true) == QUORUMKIT_PAXOS_SAVE);
  assert(quorumkit_paxos_check_vote(1, 9, 8, 9, 9, true) == QUORUMKIT_PAXOS_REFUSE);
  assert(quorumkit_paxos_check_vote(9, 9, 8, 0, 9, false) == QUORUMKIT_PAXOS_REFUSE);

  assert(quorumkit_paxos_check_vote(9, 9 + 65536, 8, 0, 9, false) == QUORUMKIT_PAXOS_SAVE);
  assert(quorumkit_paxos_check_vote(9, 9 + 65537, 8, 0, 9, false) == QUORUMKIT_PAXOS_REFUSE);
  assert(quorumkit_paxos_check_vote(INT64_MAX - 1, INT64_MAX, 0, 0, UINT64_MAX, false) == QUORUMKIT_PAXOS_SAVE);
  assert(quorumkit_paxos_check_vote(INT64_MAX, UINT64_C(1) << 63, 0, 0, 1, false) == QUORUMKIT_PAXOS_REFUSE);
  assert(quorumkit_paxos_check_vote(UINT64_MAX, 1, 0, 0, 1, false) == QUORUMKIT_PAXOS_REFUSE);
}

// B publishes a promise and a four-vote takeover. The next checkpoint
// must start an empty segment at ten. See tests/cpp/paxos/batch.cpp.
static void publish(void) {
  quorumkit_paxos_cursor cursor = {7, 7, 0};
  assert(quorumkit_paxos_cursor_valid(cursor));
  assert(quorumkit_paxos_plan_save(cursor, 102, &cursor));
  assert(cursor.base == 7 && cursor.sequence == 8 && cursor.bytes == 102);
  assert(quorumkit_paxos_plan_save(cursor, 157, &cursor));
  assert(cursor.base == 7 && cursor.sequence == 9 && cursor.bytes == 259);
  assert(quorumkit_paxos_plan_save(cursor, 0, &cursor));
  assert(cursor.base == 10 && cursor.sequence == 10 && cursor.bytes == 0);

  const uint64_t limit = 128 * 1024 * 1024;
  quorumkit_paxos_cursor full = {7, 9, limit - 96};
  assert(quorumkit_paxos_plan_save(full, 96, &cursor));
  assert(cursor.base == 7 && cursor.sequence == 10 && cursor.bytes == limit);
  assert(quorumkit_paxos_plan_save(full, 97, &cursor));
  assert(cursor.base == 10 && cursor.sequence == 10 && cursor.bytes == 0);

  const quorumkit_paxos_cursor last = {UINT64_MAX, UINT64_MAX, 0};
  assert(quorumkit_paxos_cursor_valid(last));
  assert(!quorumkit_paxos_plan_save(last, 96, &cursor));
  assert(!quorumkit_paxos_plan_save(last, 0, &cursor));
  assert(!quorumkit_paxos_plan_save(full, UINT64_MAX, &cursor));
  assert(!quorumkit_paxos_plan_save(full, 96, NULL));
  assert(cursor.base == 10 && cursor.sequence == 10 && cursor.bytes == 0);

  full.bytes = limit + 1;
  assert(!quorumkit_paxos_cursor_valid(full));
  assert(!quorumkit_paxos_plan_save(full, 0, &cursor));
}

int main(void) {
  ballots();
  checkpoints();
  publish();
  takeover();
  retry();
  delayed_replies();
  extra_reply();
  all_quorums();

  assert(!quorumkit_paxos_valid((quorumkit_paxos_configuration){5, 3, 2}));
  assert(!quorumkit_paxos_valid((quorumkit_paxos_configuration){0, 0, 0}));
  assert(!quorumkit_paxos_valid((quorumkit_paxos_configuration){65, 33, 33}));
  assert(!quorumkit_paxos_valid((quorumkit_paxos_configuration){3, UINT64_MAX, 1}));

  const quorumkit_paxos_configuration all = {64, 64, 1};
  assert(!quorumkit_paxos_prepare_full((quorumkit_paxos_configuration){0, 0, 0}, 0));
  assert(!quorumkit_paxos_prepare_full((quorumkit_paxos_configuration){65, 33, 33}, 33));
  assert(!quorumkit_paxos_prepare_full(all, 63));
  assert(quorumkit_paxos_prepare_full(all, 64));
  assert(!quorumkit_paxos_prepare_full(all, UINT64_MAX));
  assert(quorumkit_paxos_learned(all, UINT64_C(1) << 63));

  assert(!quorumkit_paxos_prepare(8, 8));

  return 0;
}
