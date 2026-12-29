#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "pair.h"
#include "quorumkit/bpcon.h"
#include "vector.h"

// D approved Shirley. Can A, B and C get D to vote for Steve?
// Save every image, drop the votes and recover from A, C and D.
// Compare the first receipt byte for byte with the Go fixture.
typedef struct {
  const quorumkit_bpcon_drawing* drawing;
  uint8_t peer;
  TestSigner* key;
  quorumkit_bpcon_image disk;
} Desk;

static quorumkit_bpcon_voter reopen(const Desk* desk) {
  return (quorumkit_bpcon_voter){desk->drawing, desk->peer, &desk->disk};
}

static void publish(Desk* desk, const quorumkit_bpcon_save* save, uint8_t kind, uint8_t* signature) {
  assert(save->size > 25 && save->text[24] == kind && save->text[save->size - 1] == desk->peer);
  desk->disk = save->image;
  sign_pair(desk->key, save->text, save->size, signature);
}

static quorumkit_bpcon_report promise(Desk* desk, uint64_t round, quorumkit_bpcon_save* page) {
  assert(quorumkit_bpcon_v2_prepare(reopen(desk), round, page) == QUORUMKIT_BPCON_READY);
  quorumkit_bpcon_report report = {page->text, page->size, {0}};
  publish(desk, page, 3, report.signature);
  return report;
}

static quorumkit_bpcon_approval approve(Desk* desk, quorumkit_bpcon_proposal proposal, uint64_t prior,
                                        const quorumkit_bpcon_report* pages) {
  quorumkit_bpcon_save save;
  assert(quorumkit_bpcon_v2_approve(reopen(desk), proposal, prior, pages, 3, &save) == QUORUMKIT_BPCON_READY);
  quorumkit_bpcon_approval approval = {.peer = desk->peer};
  publish(desk, &save, 1, approval.signature);
  return approval;
}

// Sign the three votes separately. Pack the shared body just once.
static void settle(Desk* voters, const uint8_t* seats, quorumkit_bpcon_proposal proposal,
                   const quorumkit_bpcon_approval* approvals) {
  const size_t width = 1 + QUORUMKIT_BPCON_SIGNATURE_BYTES;
  uint8_t receipt[QUORUMKIT_BPCON_MAX_VOTE_TEXT + 3 * QUORUMKIT_BPCON_SIGNATURE_BYTES + 3] = {3};
  size_t body = 0;
  for (size_t i = 0; i < 3; ++i) {
    Desk* desk = &voters[seats[i]];
    quorumkit_bpcon_save save;
    assert(quorumkit_bpcon_v2_cast(reopen(desk), proposal, approvals, 3, &save) == QUORUMKIT_BPCON_READY);
    if (i == 0) {
      body = save.size - 1;
      assert(body + 1 + 3 * width <= sizeof(receipt));
      memcpy(receipt + 1, save.text, body);
    }
    assert(save.size == body + 1 && memcmp(receipt + 1, save.text, body) == 0);

    uint8_t* pair = receipt + 1 + body + i * width;
    pair[0] = desk->peer;
    publish(desk, &save, 2, pair + 1);
    assert(quorumkit_bpcon_v2_cast(reopen(desk), proposal, approvals, 3, &save) == QUORUMKIT_BPCON_REFUSED);
  }

  const quorumkit_bpcon_certificate evidence = {receipt, 1 + body + 3 * width};
  if (proposal.round == 258) {
    assert(evidence.size == sizeof(kVotes) && memcmp(receipt, kVotes, sizeof(kVotes)) == 0);
  }
  quorumkit_bpcon_decision answer;
  assert(quorumkit_bpcon_v2_verify(voters[0].drawing, evidence, &answer) == QUORUMKIT_BPCON_VERIFIED);
  assert(answer.round == proposal.round && answer.size == proposal.size &&
         memcmp(answer.value, proposal.value, proposal.size) == 0);
  printf("Ballot %llu: %zu bytes for %s\n", (unsigned long long)answer.round, answer.size, (const char*)answer.value);
}

static void rejected(Desk* desk, quorumkit_bpcon_proposal proposal, const quorumkit_bpcon_report* pages,
                     const quorumkit_bpcon_approval* approvals) {
  quorumkit_bpcon_save untouched = {.size = 17, .text = {42}};
  quorumkit_bpcon_voter peer = reopen(desk);
  assert(quorumkit_bpcon_v2_prepare(peer, proposal.round, &untouched) == QUORUMKIT_BPCON_REFUSED);
  assert(quorumkit_bpcon_v2_prepare(peer, proposal.round, NULL) == QUORUMKIT_BPCON_INVALID_INPUT);
  assert(quorumkit_bpcon_v2_approve(peer, proposal, 0, pages, SIZE_MAX, &untouched) ==
         QUORUMKIT_BPCON_INVALID_EVIDENCE);
  assert(quorumkit_bpcon_v2_approve(peer, proposal, 0, pages, 2, &untouched) == QUORUMKIT_BPCON_INVALID_EVIDENCE);

  // The postcard drawing uses the very same keys. All six signatures
  // check out. Lean rejects the cover pages and the cover disk.
  quorumkit_bpcon_drawing card = *desk->drawing;
  card.group = (const uint8_t*)"card";
  quorumkit_bpcon_voter other = {&card, desk->peer, &desk->disk};
  assert(quorumkit_bpcon_v2_prepare(other, 259, &untouched) == QUORUMKIT_BPCON_INVALID_IMAGE);
  quorumkit_bpcon_image fresh;
  assert(quorumkit_bpcon_v2_create(&card, other.peer, &fresh) == QUORUMKIT_BPCON_READY);
  other.saved = &fresh;
  assert(quorumkit_bpcon_v2_approve(other, proposal, 0, pages, 3, &untouched) == QUORUMKIT_BPCON_REFUSED);
  assert(quorumkit_bpcon_v2_cast(other, proposal, approvals, 3, &untouched) == QUORUMKIT_BPCON_INVALID_EVIDENCE);

  quorumkit_bpcon_report copy[3] = {pages[0], pages[1], pages[1]};
  assert(quorumkit_bpcon_v2_approve(peer, proposal, 0, copy, 3, &untouched) == QUORUMKIT_BPCON_INVALID_EVIDENCE);
  copy[2] = pages[2];
  copy[2].size = SIZE_MAX;
  assert(quorumkit_bpcon_v2_approve(peer, proposal, 0, copy, 3, &untouched) == QUORUMKIT_BPCON_INVALID_EVIDENCE);

  quorumkit_bpcon_approval repeated[3] = {approvals[0], approvals[1], approvals[1]};
  assert(quorumkit_bpcon_v2_cast(peer, proposal, repeated, 3, &untouched) == QUORUMKIT_BPCON_INVALID_EVIDENCE);
  assert(quorumkit_bpcon_v2_cast(peer, proposal, approvals, SIZE_MAX, &untouched) == QUORUMKIT_BPCON_INVALID_EVIDENCE);

  // Damage each half separately. A valid signature in the other half
  // must never let a page or an approval through.
  for (size_t offset = 0; offset <= kEdSignature; offset += kEdSignature) {
    copy[2] = pages[2];
    copy[2].signature[offset] ^= 1;
    assert(quorumkit_bpcon_v2_approve(peer, proposal, 0, copy, 3, &untouched) == QUORUMKIT_BPCON_INVALID_EVIDENCE);

    repeated[2] = approvals[2];
    repeated[2].signature[offset] ^= 1;
    assert(quorumkit_bpcon_v2_cast(peer, proposal, repeated, 3, &untouched) == QUORUMKIT_BPCON_INVALID_EVIDENCE);
  }

  proposal.size--;  // The final zero belongs to the proposal.
  assert(quorumkit_bpcon_v2_cast(peer, proposal, approvals, 3, &untouched) == QUORUMKIT_BPCON_INVALID_EVIDENCE);
  proposal.size = SIZE_MAX;
  assert(quorumkit_bpcon_v2_cast(peer, proposal, approvals, 3, &untouched) == QUORUMKIT_BPCON_INVALID_INPUT);

  peer.peer = 0;
  assert(quorumkit_bpcon_v2_prepare(peer, 259, &untouched) == QUORUMKIT_BPCON_INVALID_IMAGE);
  peer = reopen(desk);
  quorumkit_bpcon_image cut = desk->disk;
  peer.saved = &cut;
  cut.bytes[2 + strlen("QuorumKit/BPCon/")] = '1';
  assert(quorumkit_bpcon_v2_prepare(peer, 259, &untouched) == QUORUMKIT_BPCON_INVALID_IMAGE);
  cut = desk->disk;

  for (size_t i = 0; i < desk->disk.size; ++i) {
    cut.size = i;
    assert(quorumkit_bpcon_v2_prepare(peer, 259, &untouched) == QUORUMKIT_BPCON_INVALID_IMAGE);
  }
  cut.size = SIZE_MAX;
  assert(quorumkit_bpcon_v2_prepare(peer, 259, &untouched) == QUORUMKIT_BPCON_INVALID_IMAGE);
  assert(untouched.size == 17 && untouched.text[0] == 42 && untouched.image.size == 0);
}

static void recover(Desk* voters) {
  Desk* a = &voters[0];
  Desk* b = &voters[1];
  Desk* c = &voters[2];
  Desk* d = &voters[3];

  quorumkit_bpcon_proposal steve = {258, (const uint8_t*)"Steve", 6};
  quorumkit_bpcon_proposal shirley = {258, (const uint8_t*)"Shirley", 7};
  quorumkit_bpcon_save pages[6];
  const quorumkit_bpcon_report blank[] = {promise(a, 258, &pages[0]), promise(c, 258, &pages[1]),
                                          promise(d, 258, &pages[2])};
  const quorumkit_bpcon_approval abc[] = {approve(a, steve, 0, blank), approve(b, steve, 0, blank),
                                          approve(c, steve, 0, blank)};
  approve(d, shirley, 0, blank);

  rejected(d, steve, blank, abc);
  quorumkit_bpcon_save save;
  assert(quorumkit_bpcon_v2_approve(reopen(d), steve, 0, blank, 3, &save) == QUORUMKIT_BPCON_REFUSED);

  // Raise C's promise before the approvals arrive. D can still vote.
  const quorumkit_bpcon_report early = promise(c, 259, &pages[3]);
  assert(quorumkit_bpcon_v2_cast(reopen(c), steve, abc, 3, &save) == QUORUMKIT_BPCON_REFUSED);
  settle(voters, (const uint8_t[]){0, 1, 3}, steve, abc);

  quorumkit_bpcon_status status;
  assert(quorumkit_bpcon_v2_reopen(reopen(c), &status) == QUORUMKIT_BPCON_READY);
  assert(status.floor == 259 && status.last_approval == 258 && !status.last_vote && status.approval_count == 1);
  assert(quorumkit_bpcon_v2_reopen(reopen(d), &status) == QUORUMKIT_BPCON_READY);
  assert(status.floor == 258 && status.last_approval == 258 && status.last_vote == 258);

  // Drop the receipt and leave B offline. C's approval and A's approval
  // back Steve. The votes from A and D rule out a fresh name.
  const quorumkit_bpcon_report next[] = {promise(a, 259, &pages[4]), early, promise(d, 259, &pages[5])};
  ++steve.round;
  ++shirley.round;
  assert(quorumkit_bpcon_v2_approve(reopen(d), steve, 258, blank, 3, &save) == QUORUMKIT_BPCON_REFUSED);
  assert(quorumkit_bpcon_v2_approve(reopen(d), shirley, 258, next, 3, &save) == QUORUMKIT_BPCON_REFUSED);
  assert(quorumkit_bpcon_v2_approve(reopen(d), steve, 0, next, 3, &save) == QUORUMKIT_BPCON_REFUSED);

  const quorumkit_bpcon_approval acd[] = {approve(a, steve, 258, next), approve(c, steve, 258, next),
                                          approve(d, steve, 258, next)};
  settle(voters, (const uint8_t[]){0, 2, 3}, steve, acd);
  assert(quorumkit_bpcon_v2_reopen(reopen(d), &status) == QUORUMKIT_BPCON_READY);
  assert(status.floor == 259 && status.last_approval == 259 && status.last_vote == 259 && status.approval_count == 2);
}

int main(void) {
  read_book();
  quorumkit_bpcon_key keys[4];
  const quorumkit_bpcon_drawing drawing = {(const uint8_t*)"book", 4, 7, keys, 4, 3};
  Desk voters[4] = {0};
  for (uint8_t i = 0; i < 4; ++i) {
    voters[i].drawing = &drawing;
    voters[i].peer = i;
    voters[i].key = test_signer(i, keys[i].bytes);
  }

  for (uint8_t i = 0; i < 4; ++i) {
    assert(quorumkit_bpcon_v2_create(&drawing, i, &voters[i].disk) == QUORUMKIT_BPCON_READY);
  }

  quorumkit_bpcon_status status;
  assert(quorumkit_bpcon_v2_reopen(reopen(voters), &status) == QUORUMKIT_BPCON_READY);
  assert(!status.floor && !status.last_approval && !status.last_vote && !status.approval_count);
  const quorumkit_bpcon_voter missing = {&drawing, 0, NULL};
  assert(quorumkit_bpcon_v2_reopen(missing, &status) == QUORUMKIT_BPCON_INVALID_IMAGE);
  assert(quorumkit_bpcon_v2_reopen(reopen(voters), NULL) == QUORUMKIT_BPCON_INVALID_INPUT);

  recover(voters);
  for (uint8_t i = 0; i < 4; ++i) {
    free_signer(voters[i].key);
  }
}
