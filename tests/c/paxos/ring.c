#include "quorumkit/paxos/ring.h"

#include <assert.h>

// Can C finish the drawing if B goes down right after saving Steve?
// Replay HistoryTests/Ring.lean. Keep both old packets through takeover.
static const uint8_t abcde[] = {0, 1, 2, 3, 4};
static const uint8_t adec[] = {0, 3, 4, 2};
static const quorumkit_paxos_ring_route first = {5, 1, {abcde, 5}};
static const quorumkit_paxos_ring_route second = {5, 6, {adec, 4}};

static void drawing(void) {
  assert(quorumkit_paxos_ring_valid(first));
  for (uint64_t peer = 0; peer < 5; ++peer) {
    assert(quorumkit_paxos_ring_prepare(first, peer, 0, 0) == (peer < 3));
    assert(!quorumkit_paxos_ring_prepare(first, peer, 1, 0));
    assert(!quorumkit_paxos_ring_prepare(first, peer, 0, 1));
  }

  uint64_t source = UINT64_MAX;
  const quorumkit_paxos_promise replies[] = {{0, 1, 0}, {1, 1, 0}, {2, 1, 0}};
  assert(quorumkit_paxos_ring_select(first, replies, 3, &source));
  assert(source == 5);  // A can pick Steve.

  quorumkit_paxos_ring_packet vote = {first, 0, 1, 1, {NULL, 0}};
  assert(quorumkit_paxos_ring_advance(first, 0, QUORUMKIT_PAXOS_RING_LOCAL, vote, 0, false));
  vote.passed = (quorumkit_paxos_ring_path){abcde, 1};
  assert(quorumkit_paxos_ring_advance(first, 1, 0, vote, 0, false));

  // B saved Steve. Lose B's reply. A cannot bypass B. Reopen B and
  // repeat the packet with the same bytes, then try another name.
  assert(!quorumkit_paxos_ring_advance(first, 2, 0, vote, 0, false));
  assert(quorumkit_paxos_ring_advance(first, 1, 0, vote, 1, true));
  assert(!quorumkit_paxos_ring_advance(first, 1, 0, vote, 1, false));
  assert(!quorumkit_paxos_ring_advance(first, 1, 0, vote, 2, true));

  vote.passed.count = 2;
  assert(!quorumkit_paxos_ring_complete(vote, 1));
  assert(!quorumkit_paxos_ring_notice(vote, 3, 2));
  assert(!quorumkit_paxos_ring_advance(first, 2, 0, vote, 0, false));
  assert(quorumkit_paxos_ring_advance(first, 2, 1, vote, 0, false));
  assert(quorumkit_paxos_ring_advance(first, 2, 1, vote, 1, true));

  quorumkit_paxos_ring_packet decision = vote;
  decision.passed.count = 3;
  assert(quorumkit_paxos_ring_complete(decision, 2));
  assert(!quorumkit_paxos_ring_complete(decision, 0));
  assert(!quorumkit_paxos_ring_advance(first, 3, 2, decision, 0, false));

  // D and E join the voting path in ballot six. They must copy Steve
  // from A even if nobody has heard C's decision yet.
  assert(quorumkit_paxos_ring_prepare(second, 0, 0, 1));
  assert(quorumkit_paxos_ring_prepare(second, 3, 0, 0));
  assert(quorumkit_paxos_ring_prepare(second, 4, 0, 0));
  const quorumkit_paxos_promise later[] = {{0, 6, 1}, {3, 6, 0}, {4, 6, 0}};
  assert(quorumkit_paxos_ring_select(second, later, 3, &source));
  assert(source == 0);

  assert(!quorumkit_paxos_ring_advance(second, 4, 1, vote, 0, false));
  quorumkit_paxos_ring_packet retry = {second, 0, 1, 6, {adec, 0}};
  assert(quorumkit_paxos_ring_advance(second, 0, QUORUMKIT_PAXOS_RING_LOCAL, retry, 1, true));
  retry.passed.count = 1;
  assert(quorumkit_paxos_ring_advance(second, 3, 0, retry, 0, false));
  retry.passed.count = 2;
  assert(quorumkit_paxos_ring_advance(second, 4, 3, retry, 0, false));
  retry.passed.count = 3;
  assert(quorumkit_paxos_ring_complete(retry, 4));

  // Both announcements travel on their own path. Stop at the peer
  // just before the last voter. A loop would deliver to C or E twice.
  for (uint64_t peer = 0; peer < 5; ++peer) {
    for (uint64_t sender = 0; sender < 5; ++sender) {
      assert(quorumkit_paxos_ring_notice(decision, peer, sender) == (peer != 2 && (sender + 1) % 5 == peer));
      const bool next = (sender == 4 && peer == 2) || (sender == 2 && peer == 0) || (sender == 0 && peer == 3);
      assert(quorumkit_paxos_ring_notice(retry, peer, sender) == next);
    }
  }
}

static void wrong_packet(void) {
  quorumkit_paxos_ring_packet packet = {first, 0, 1, 1, {abcde, 2}};
  const quorumkit_paxos_ring_route changed = {5, 1, {abcde, 4}};
  assert(quorumkit_paxos_ring_valid(changed));
  assert(!quorumkit_paxos_ring_advance(changed, 2, 1, packet, 0, false));

  packet.owner = 3;
  assert(!quorumkit_paxos_ring_advance(first, 2, 1, packet, 0, false));
  packet.owner = 0;
  packet.slot = 2;
  assert(!quorumkit_paxos_ring_advance(first, 2, 1, packet, 0, false));
  packet.slot = 1;
  packet.ballot = 6;
  assert(!quorumkit_paxos_ring_advance(first, 2, 1, packet, 0, false));
  packet.ballot = 1;
  packet.passed = (quorumkit_paxos_ring_path){(const uint8_t[]){1, 1}, 2};
  assert(!quorumkit_paxos_ring_advance(first, 2, 1, packet, 0, false));
  packet.passed = (quorumkit_paxos_ring_path){NULL, 2};
  assert(!quorumkit_paxos_ring_advance(first, 2, 1, packet, 0, false));
  packet.passed = (quorumkit_paxos_ring_path){abcde, SIZE_MAX};
  assert(!quorumkit_paxos_ring_complete(packet, 2));
  assert(!quorumkit_paxos_ring_notice(packet, 3, 2));

  const quorumkit_paxos_promise wrong[] = {{0, 1, 0}, {2, 1, 0}, {1, 1, 0}};
  uint64_t source = 7;
  assert(!quorumkit_paxos_ring_select(first, wrong, 3, &source));
  assert(!quorumkit_paxos_ring_select(first, wrong, SIZE_MAX, &source));
  assert(!quorumkit_paxos_ring_select(first, NULL, 3, &source));
  assert(!quorumkit_paxos_ring_select(first, wrong, 3, NULL));
  assert(source == 7);
}

// Try every five-position path in a five-peer group. A must come first.
// B through E can take any of the remaining positions exactly once.
static void paths(void) {
  uint8_t ids[5];
  const quorumkit_paxos_ring_route route = {5, 1, {ids, 5}};
  size_t valid = 0;
  for (unsigned int i = 0; i < 3125; ++i) {
    unsigned int code = i;
    unsigned int seen = 0;
    for (size_t j = 0; j < 5; ++j) {
      ids[j] = code % 5;
      code /= 5;
      seen |= 1u << ids[j];
    }

    const bool allowed = quorumkit_paxos_ring_valid(route);
    assert(allowed == (ids[0] == 0 && seen == 31));
    valid += allowed;
  }
  assert(valid == 24);
}

static void limits(void) {
  assert(!quorumkit_paxos_ring_valid((quorumkit_paxos_ring_route){5, 0, {abcde, 5}}));
  assert(!quorumkit_paxos_ring_valid((quorumkit_paxos_ring_route){5, 1, {abcde, 2}}));
  assert(!quorumkit_paxos_ring_valid((quorumkit_paxos_ring_route){5, 1, {NULL, 5}}));
  assert(!quorumkit_paxos_ring_valid((quorumkit_paxos_ring_route){5, 1, {abcde, SIZE_MAX}}));
  assert(!quorumkit_paxos_ring_valid((quorumkit_paxos_ring_route){65, 1, {abcde, 5}}));
  assert(!quorumkit_paxos_ring_valid((quorumkit_paxos_ring_route){3, 1, {adec, 2}}));

  const quorumkit_paxos_ring_route one = {1, UINT64_MAX, {abcde, 1}};
  const quorumkit_paxos_ring_packet only = {one, 0, 1, UINT64_MAX, {abcde, 1}};
  assert(quorumkit_paxos_ring_complete(only, 0));
  assert(!quorumkit_paxos_ring_notice(only, 0, 0));

  uint8_t path[64];
  for (uint8_t i = 0; i < 64; ++i) {
    path[i] = 63 - i;
  }
  const quorumkit_paxos_ring_route large = {64, 64, {path, 64}};
  const quorumkit_paxos_ring_packet last = {large, 63, 1, 64, {path, 33}};
  assert(quorumkit_paxos_ring_complete(last, 31));
  assert(quorumkit_paxos_ring_notice(last, 30, 31));
}

int main(void) {
  drawing();
  wrong_packet();
  paths();
  limits();
  return 0;
}
