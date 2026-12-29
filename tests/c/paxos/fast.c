#include "quorumkit/paxos/fast.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

// Who owns the drawing after losing every reply? A opens round one.
// B hears Shirley first. The other four voters hear Steve. Recover
// from ABC, starting with B's promise. See HistoryTests.FastDrawing.
typedef quorumkit_paxos_fast_command Command;
typedef quorumkit_paxos_fast_configuration Group;
typedef quorumkit_paxos_fast_promise Promise;
typedef quorumkit_paxos_fast_vote Vote;

static const Group rules = {5, 3, 3, 4};
static const uint8_t steve[] = "Steve";
static const uint8_t shirley[] = "Shirley";
static const Command alice = {steve, sizeof steve - 1};
static const Command bob = {shirley, sizeof shirley - 1};
static const Vote empty = {0};

static bool equal(Command x, Command y) {
  return x.size == y.size && (x.size == 0 || memcmp(x.bytes, y.bytes, x.size) == 0);
}

// Ask for the two rounds separately. After the last fast invitation,
// the next classic round might no longer fit on disk.
static void rounds(void) {
  const quorumkit_paxos_round_kind fast = QUORUMKIT_PAXOS_FAST_ROUND;
  const quorumkit_paxos_round_kind classic = QUORUMKIT_PAXOS_CLASSIC_ROUND;
  const uint64_t floors[] = {0, 1, 2, 3, 10, INT64_MAX, UINT64_MAX - 128, UINT64_MAX - 1, UINT64_MAX};

  for (uint64_t size = 1; size <= 64; ++size) {
    for (size_t i = 0; i < sizeof floors / sizeof *floors; ++i) {
      const uint64_t floor = floors[i];
      for (uint64_t peer = 0; peer < size; ++peer) {
        uint64_t odd = 0;
        uint64_t even = 0;
        for (uint64_t n = floor; n < UINT64_MAX && (!odd || !even); ++n) {
          if (n / 2 % size != peer) {
            continue;
          }

          if (n % 2 == 0) {
            odd = n + 1;
          } else {
            even = n + 1;
          }
        }

        uint64_t next;
        assert(quorumkit_paxos_fast_next_round(size, peer, floor, fast, &next));
        assert(next == odd);
        assert(quorumkit_paxos_fast_kind(next) == (odd ? fast : QUORUMKIT_PAXOS_NO_ROUND));

        assert(quorumkit_paxos_fast_next_round(size, peer, floor, classic, &next));
        assert(next == even);
        assert(quorumkit_paxos_fast_kind(next) == (even ? classic : QUORUMKIT_PAXOS_NO_ROUND));
      }
    }
  }

  uint64_t next = 7;
  assert(!quorumkit_paxos_fast_next_round(0, 0, 0, fast, &next));
  assert(!quorumkit_paxos_fast_next_round(65, 0, 0, classic, &next));
  assert(!quorumkit_paxos_fast_next_round(3, 3, 0, fast, &next));
  assert(!quorumkit_paxos_fast_next_round(3, 0, 0, QUORUMKIT_PAXOS_NO_ROUND, &next));
  assert(!quorumkit_paxos_fast_next_round(3, 0, 0, classic, NULL));
  assert(next == 7);
}

static void drawing(void) {
  assert(quorumkit_paxos_fast_valid(rules));
  assert(!quorumkit_paxos_fast_valid((Group){5, 3, 3, 3}));
  assert(!quorumkit_paxos_fast_valid((Group){5, 3, 2, 4}));
  assert(!quorumkit_paxos_fast_valid((Group){5, 3, 3, 6}));
  assert(!quorumkit_paxos_fast_valid((Group){0}));
  assert(!quorumkit_paxos_fast_valid((Group){65, 65, 65, 65}));
  assert(!quorumkit_paxos_fast_valid((Group){5, 3, 3, UINT64_MAX}));

  Promise first[3];
  for (size_t i = 0; i < 3; ++i) {
    assert(quorumkit_paxos_fast_prepare(rules, i, 0, 0, 1));
    first[i] = (Promise){i, 1, empty};
  }
  const Command* fixed = &bob;
  assert(quorumkit_paxos_fast_invite(rules, 0, 1, first, 3, NULL, &fixed));
  assert(!fixed);

  Vote saved[5];
  for (size_t i = 0; i < 5; ++i) {
    saved[i] = (Vote){1, i == 1 ? bob : alice};
    assert(quorumkit_paxos_fast_cast(rules, i, 0, i < 3 ? 1 : 0, empty, fixed, saved[i]));
  }
  assert(quorumkit_paxos_fast_learned(rules, 1, 29));
  assert(!quorumkit_paxos_fast_learned(rules, 1, 13));
  assert(!quorumkit_paxos_fast_learned(rules, 1, 13 | (UINT64_C(1) << 63)));

  // B reopens. An exact repeat can get an answer. Steve cannot.
  assert(quorumkit_paxos_fast_cast(rules, 1, 0, 1, saved[1], fixed, saved[1]));
  assert(!quorumkit_paxos_fast_cast(rules, 1, 0, 1, saved[1], fixed, saved[0]));
  assert(!quorumkit_paxos_fast_prepare(rules, 0, 0, 1, 1));

  Promise second[] = {{1, 2, saved[1]}, {0, 2, saved[0]}, {2, 2, saved[2]}};
  for (size_t i = 0; i < 3; ++i) {
    assert(quorumkit_paxos_fast_prepare(rules, i, 0, 1, 2));
  }
  assert(quorumkit_paxos_fast_invite(rules, 0, 2, second, 3, &bob, &fixed));
  assert(fixed == &second[1].previous.command && equal(*fixed, alice));

  const Vote recovered = {2, alice};
  for (size_t i = 0; i < 3; ++i) {
    assert(quorumkit_paxos_fast_cast(rules, i, 0, 2, saved[i], fixed, recovered));
  }
  assert(quorumkit_paxos_fast_learned(rules, 2, 7));
  assert(!quorumkit_paxos_fast_learned(rules, 2, 3));
  assert(!quorumkit_paxos_fast_learned(rules, 0, 31));
}

// Try every assignment of no vote, Steve or Shirley to five disks.
// Hide any two. Count decisions on disk before asking the coordinator.
static void missing_replies(void) {
  size_t calls = 0;
  size_t winners = 0;
  for (int image = 0; image < 243; ++image) {
    int remaining = image;
    Vote votes[5];
    int count[3] = {0};
    for (size_t i = 0; i < 5; ++i) {
      const int name = remaining % 3;
      remaining /= 3;
      ++count[name];
      votes[i] = name == 0 ? empty : (Vote){1, name == 1 ? alice : bob};
    }

    for (size_t x = 0; x < 5; ++x) {
      for (size_t y = x + 1; y < 5; ++y) {
        Promise replies[3];
        size_t n = 0;
        for (size_t i = 0; i < 5; ++i) {
          if (i != x && i != y) {
            replies[n++] = (Promise){i, 2, votes[i]};
          }
        }

        const Command* proposals[] = {&alice, &bob};
        for (size_t i = 0; i < 2; ++i) {
          const Command* fixed = NULL;
          assert(quorumkit_paxos_fast_invite(rules, 0, 2, replies, n, proposals[i], &fixed));
          assert(fixed);
          ++calls;
          if (count[1] >= 4 || count[2] >= 4) {
            assert(equal(*fixed, count[1] >= 4 ? alice : bob));
            ++winners;
          }
        }
      }
    }
  }
  assert(calls == 4860 && winners == 440);
  printf("recoveries=%zu hidden decisions=%zu\n", calls, winners);
}

static void invalid(void) {
  Promise replies[] = {{0, 2, empty}, {1, 2, empty}, {2, 2, empty}};
  const Command* fixed = &bob;
  assert(!quorumkit_paxos_fast_invite(rules, 0, 2, replies, 3, NULL, &fixed));
  assert(!quorumkit_paxos_fast_invite(rules, 1, 2, replies, 3, &alice, &fixed));
  assert(!quorumkit_paxos_fast_invite(rules, 0, 2, replies, 2, &alice, &fixed));
  assert(!quorumkit_paxos_fast_invite(rules, 0, 2, replies, 6, &alice, &fixed));
  assert(!quorumkit_paxos_fast_invite(rules, 0, 2, NULL, 3, &alice, &fixed));
  assert(!quorumkit_paxos_fast_invite(rules, 0, 2, replies, 3, &alice, NULL));

  const Command large = {steve, QUORUMKIT_PAXOS_FAST_MAX_BYTES + 1};
  assert(!quorumkit_paxos_fast_invite(rules, 0, 2, replies, 3, &large, &fixed));
  const Promise bad[] = {{1, 2, empty},      {5, 2, empty},      {2, 1, empty},         {2, 2, {2, alice}},
                         {2, 2, {0, alice}}, {2, 2, {1, large}}, {2, 2, {1, {NULL, 1}}}};
  for (size_t i = 0; i < sizeof bad / sizeof *bad; ++i) {
    replies[2] = bad[i];
    assert(!quorumkit_paxos_fast_invite(rules, 0, 2, replies, 3, &alice, &fixed));
  }

  const Promise conflict[] = {{0, 3, {2, alice}}, {2, 3, {2, bob}}, {1, 3, empty}};
  assert(!quorumkit_paxos_fast_invite(rules, 1, 3, conflict, 3, &alice, &fixed));
  assert(fixed == &bob);

  assert(!quorumkit_paxos_fast_prepare(rules, 0, 0, 0, 0));
  assert(!quorumkit_paxos_fast_prepare(rules, 0, 1, 0, 1));
  assert(!quorumkit_paxos_fast_prepare(rules, 5, 0, 0, 1));
  assert(!quorumkit_paxos_fast_cast(rules, 0, 0, 0, empty, NULL, empty));
  const Vote vote = {2, alice};
  assert(!quorumkit_paxos_fast_cast(rules, 0, 0, 1, empty, NULL, vote));
  assert(!quorumkit_paxos_fast_cast(rules, 0, 0, 1, empty, &bob, vote));
  assert(!quorumkit_paxos_fast_cast(rules, 0, 1, 1, empty, &alice, vote));
  assert(!quorumkit_paxos_fast_cast(rules, 0, 0, 1, vote, &alice, vote));
  assert(!quorumkit_paxos_fast_cast(rules, 0, 0, 3, vote, &alice, vote));
  assert(!quorumkit_paxos_fast_cast(rules, 0, 0, 1, empty, &large, vote));
  assert(!quorumkit_paxos_fast_cast(rules, 0, 0, 1, empty, &alice, (Vote){2, large}));
}

static void bytes(void) {
  const Command blank = {NULL, 0};
  const Command* fixed = NULL;
  Promise replies[] = {{2, 3, {2, blank}}, {1, 3, {1, alice}}, {0, 3, {1, bob}}};
  assert(quorumkit_paxos_fast_invite(rules, 1, 3, replies, 3, NULL, &fixed));
  assert(fixed && equal(*fixed, blank));
  assert(quorumkit_paxos_fast_cast(rules, 4, 1, 0, empty, fixed, (Vote){3, blank}));
  assert(!quorumkit_paxos_fast_cast(rules, 4, 1, 0, empty, fixed, (Vote){3, bob}));

  // Three buffers agree through the first 1,023 bytes. Only two match.
  uint8_t names[3][QUORUMKIT_PAXOS_FAST_MAX_BYTES] = {0};
  names[0][sizeof names[0] - 1] = 1;
  for (size_t i = 0; i < 3; ++i) {
    replies[i].previous = (Vote){1, {names[i], sizeof names[i]}};
  }
  assert(quorumkit_paxos_fast_invite(rules, 1, 3, replies, 3, NULL, &fixed));
  assert(fixed && equal(*fixed, replies[2].previous.command));
  assert(!equal(*fixed, replies[0].previous.command));

  const Group all = {64, 64, 1, 33};
  Promise table[64];
  for (size_t i = 0; i < 64; ++i) {
    assert(quorumkit_paxos_fast_prepare(all, i, 63, 0, UINT64_MAX));
    table[i] = (Promise){i, UINT64_MAX, empty};
  }
  assert(quorumkit_paxos_fast_invite(all, 63, UINT64_MAX, table, 64, &blank, &fixed));
  assert(fixed == &blank);
  table[63].previous = (Vote){UINT64_MAX - 1, alice};
  assert(quorumkit_paxos_fast_invite(all, 63, UINT64_MAX, table, 64, NULL, &fixed));
  assert(fixed == &table[63].previous.command);
  assert(quorumkit_paxos_fast_learned(all, UINT64_MAX - 1, UINT64_C(1) << 63));
  assert(!quorumkit_paxos_fast_learned(all, UINT64_MAX, UINT32_MAX));
  assert(quorumkit_paxos_fast_learned(all, UINT64_MAX, UINT32_MAX | (UINT64_C(1) << 63)));
}

int main(void) {
  rounds();
  drawing();
  missing_replies();
  invalid();
  bytes();
  return 0;
}
