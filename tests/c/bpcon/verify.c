#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "fixture.h"
#include "quorumkit/bpcon.h"

// Ada brings a copy of the receipt home. Can Bo check it without
// reaching the shop? Pin the Moon shop keys from the test vector once.
// Give the cashier control of every byte of the copy.
static void reject(const quorumkit_bpcon_drawing* drawing, quorumkit_bpcon_certificate copy,
                   quorumkit_bpcon_result expected) {
  quorumkit_bpcon_decision answer = {.round = 17, .size = 1, .value = {42}};
  assert(quorumkit_bpcon_verify(drawing, copy, &answer) == expected);
  assert(answer.round == 17 && answer.size == 1 && answer.value[0] == 42);
}

static void enrollment(quorumkit_bpcon_drawing shop, quorumkit_bpcon_certificate copy) {
  reject(NULL, copy, QUORUMKIT_BPCON_INVALID_DRAWING);

  quorumkit_bpcon_drawing other = shop;
  other.group = (const uint8_t*)"mars";
  reject(&other, copy, QUORUMKIT_BPCON_WRONG_STATEMENT);
  other.group_size = 0;
  reject(&other, copy, QUORUMKIT_BPCON_INVALID_DRAWING);
  other.group_size = SIZE_MAX;
  reject(&other, copy, QUORUMKIT_BPCON_INVALID_DRAWING);

  other = shop;
  ++other.slot;
  reject(&other, copy, QUORUMKIT_BPCON_WRONG_STATEMENT);
  other.slot = 0;
  reject(&other, copy, QUORUMKIT_BPCON_INVALID_DRAWING);

  other = shop;
  ++other.configuration;
  reject(&other, copy, QUORUMKIT_BPCON_WRONG_STATEMENT);
  other.configuration = 0;
  reject(&other, copy, QUORUMKIT_BPCON_INVALID_DRAWING);

  // Even replacing C, who never signed, changes the drawing.
  quorumkit_bpcon_key keys[4];
  memcpy(keys, shop.voters, sizeof(keys));
  other = shop;
  other.voters = keys;
  keys[2].bytes[0] ^= 1;
  reject(&other, copy, QUORUMKIT_BPCON_WRONG_STATEMENT);
  keys[2] = keys[1];
  reject(&other, copy, QUORUMKIT_BPCON_INVALID_DRAWING);
  other.voter_count = 3;
  reject(&other, copy, QUORUMKIT_BPCON_INVALID_DRAWING);
  other.voter_count = SIZE_MAX;
  reject(&other, copy, QUORUMKIT_BPCON_INVALID_DRAWING);
}

int main(void) {
  quorumkit_bpcon_key keys[4];
  memcpy(keys, kReceipt + 40, sizeof(keys));
  const quorumkit_bpcon_drawing moon = {(const uint8_t*)"moon", 4, 7, keys, 4, 3};

  uint8_t bytes[sizeof(kReceipt)];
  memcpy(bytes, kReceipt, sizeof(bytes));
  const quorumkit_bpcon_certificate copy = {bytes, sizeof(bytes)};
  quorumkit_bpcon_decision answer;
  assert(quorumkit_bpcon_verify(&moon, copy, &answer) == QUORUMKIT_BPCON_VERIFIED);
  assert(answer.round == 258 && answer.size == 6 && memcmp(answer.value, "Steve", 6) == 0);
  printf("Moon ballot %llu: %s\n", (unsigned long long)answer.round, (const char*)answer.value);

  enrollment(moon, copy);
  assert(quorumkit_bpcon_verify(&moon, copy, NULL) == QUORUMKIT_BPCON_MALFORMED);
  reject(&moon, (quorumkit_bpcon_certificate){NULL, 1}, QUORUMKIT_BPCON_MALFORMED);
  reject(&moon, (quorumkit_bpcon_certificate){bytes, SIZE_MAX}, QUORUMKIT_BPCON_MALFORMED);

  for (size_t i = 0; i < sizeof(bytes); ++i) {
    const quorumkit_bpcon_certificate short_copy = {bytes, i};
    assert(quorumkit_bpcon_verify(&moon, short_copy, &answer) != QUORUMKIT_BPCON_VERIFIED);

    bytes[i] ^= 1;
    assert(quorumkit_bpcon_verify(&moon, copy, &answer) != QUORUMKIT_BPCON_VERIFIED);
    bytes[i] ^= 1;
  }

  // The last voter is D. Copy B's entire signed vote into D's place.
  const size_t last = sizeof(bytes) - 65;
  memcpy(bytes + last, bytes + last - 65, 65);
  reject(&moon, copy, QUORUMKIT_BPCON_BAD_SIGNERS);
  bytes[last] = 3;
  reject(&moon, copy, QUORUMKIT_BPCON_BAD_SIGNATURE);
  bytes[last] = 4;
  reject(&moon, copy, QUORUMKIT_BPCON_BAD_SIGNERS);
  bytes[0] = 2;
  reject(&moon, (quorumkit_bpcon_certificate){bytes, last}, QUORUMKIT_BPCON_BAD_SIGNERS);

  assert(answer.round == 258 && answer.size == 6 && memcmp(answer.value, "Steve", 6) == 0);
  puts("Two copies of B: rejected");
}
