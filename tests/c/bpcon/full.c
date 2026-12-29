#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pair.h"
#include "quorumkit/bpcon.h"

// Can the last voter remember sixteen names, vote and still send its
// whole page? Give each name the full 1,024 bytes. Only the last byte
// changes. Try to add a seventeenth name before the first vote.
enum { kVoters = 64, kLast = 63, kNames = 16, kQuorum = 43 };

typedef struct {
  TestSigner* key;
  quorumkit_bpcon_image disk;
  quorumkit_bpcon_save page;
} Seat;

static void promise(const quorumkit_bpcon_drawing* drawing, Seat* seats, uint64_t round,
                    quorumkit_bpcon_report* reports) {
  for (uint8_t i = 0; i < kVoters; ++i) {
    Seat* seat = &seats[i];
    const quorumkit_bpcon_voter peer = {drawing, i, &seat->disk};
    assert(quorumkit_bpcon_v2_prepare(peer, round, &seat->page) == QUORUMKIT_BPCON_READY);
    seat->disk = seat->page.image;

    reports[i].text = seat->page.text;
    reports[i].size = seat->page.size;
    sign_pair(seat->key, reports[i].text, reports[i].size, reports[i].signature);
  }
}

static void fill(const quorumkit_bpcon_drawing* drawing, Seat* seats) {
  const quorumkit_bpcon_voter last = {drawing, kLast, &seats[kLast].disk};
  uint8_t name[1024] = {0};
  quorumkit_bpcon_proposal proposal = {1, name, sizeof(name)};
  quorumkit_bpcon_report reports[kVoters];
  quorumkit_bpcon_save save;
  for (; proposal.round <= kNames; ++proposal.round) {
    promise(drawing, seats, proposal.round, reports);
    name[sizeof(name) - 1] = (uint8_t)proposal.round;
    assert(quorumkit_bpcon_v2_approve(last, proposal, 0, reports, kVoters, &save) == QUORUMKIT_BPCON_READY);
    seats[kLast].disk = save.image;
  }

  promise(drawing, seats, proposal.round, reports);
  name[sizeof(name) - 1] = kNames + 1;
  assert(quorumkit_bpcon_v2_approve(last, proposal, 0, reports, kVoters, &save) == QUORUMKIT_BPCON_REFUSED);

  // Replacing an old approval for the same name still works. Include
  // voter 63 in both checks to exercise the high bit of the voter set.
  name[sizeof(name) - 1] = 1;
  quorumkit_bpcon_approval approvals[kQuorum];
  for (uint8_t i = 0; i < kQuorum; ++i) {
    const uint8_t id = i == kQuorum - 1 ? kLast : i;
    const quorumkit_bpcon_voter peer = {drawing, id, &seats[id].disk};
    assert(quorumkit_bpcon_v2_approve(peer, proposal, 0, reports, kVoters, &save) == QUORUMKIT_BPCON_READY);
    seats[id].disk = save.image;

    approvals[i].peer = id;
    sign_pair(seats[id].key, save.text, save.size, approvals[i].signature);
  }

  assert(quorumkit_bpcon_v2_cast(last, proposal, approvals, kQuorum, &save) == QUORUMKIT_BPCON_READY);
  seats[kLast].disk = save.image;
  assert(last.saved->size == QUORUMKIT_BPCON_MAX_IMAGE);

  promise(drawing, seats, UINT64_MAX, reports);
  assert(reports[kLast].size == QUORUMKIT_BPCON_MAX_TEXT);
  quorumkit_bpcon_status status;
  assert(quorumkit_bpcon_v2_reopen(last, &status) == QUORUMKIT_BPCON_READY);
  assert(status.floor == UINT64_MAX && status.approval_count == kNames);
  assert(status.last_approval == proposal.round && status.last_vote == proposal.round);

  assert(quorumkit_bpcon_v2_prepare(last, UINT64_MAX, &save) == QUORUMKIT_BPCON_REFUSED);

  const uint64_t prior = proposal.round;
  proposal.round = UINT64_MAX;
  assert(quorumkit_bpcon_v2_approve(last, proposal, prior, reports, kVoters, &save) == QUORUMKIT_BPCON_READY);
  printf("Voter 63: %zu bytes on disk, %zu bytes to sign\n", last.saved->size, reports[kLast].size);
}

int main(void) {
  uint8_t group[255];
  memset(group, 'M', sizeof(group));
  quorumkit_bpcon_key keys[kVoters];
  const quorumkit_bpcon_drawing registry = {group, sizeof(group), UINT64_MAX, keys, kVoters, UINT64_MAX};
  Seat* seats = calloc(kVoters, sizeof(Seat));
  assert(seats);
  for (uint8_t i = 0; i < kVoters; ++i) {
    seats[i].key = test_signer(i, keys[i].bytes);
  }

  for (uint8_t i = 0; i < kVoters; ++i) {
    assert(quorumkit_bpcon_v2_create(&registry, i, &seats[i].disk) == QUORUMKIT_BPCON_READY);
  }
  fill(&registry, seats);

  for (uint8_t i = 0; i < kVoters; ++i) {
    free_signer(seats[i].key);
  }
  free(seats);
}
