#include <assert.h>
#include <openssl/evp.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "fixture.h"
#include "quorumkit/bpcon.h"
#include "vector.h"

// Alice brings a copy of the receipt home. Can Bob check it without
// reaching the Registry? Pin the roster before the drawing. Give the desk
// control of every byte of the receipt.
static void reject(const quorumkit_bpcon_drawing* drawing, quorumkit_bpcon_certificate copy,
                   quorumkit_bpcon_result expected) {
  quorumkit_bpcon_decision answer = {.round = 17, .size = 1, .value = {42}};
  assert(quorumkit_bpcon_v2_verify(drawing, copy, &answer) == expected);
  assert(answer.round == 17 && answer.size == 1 && answer.value[0] == 42);
}

static void enrollment(quorumkit_bpcon_drawing registry, quorumkit_bpcon_certificate copy) {
  reject(NULL, copy, QUORUMKIT_BPCON_INVALID_DRAWING);

  quorumkit_bpcon_drawing other = registry;
  other.group = (const uint8_t*)"card";
  reject(&other, copy, QUORUMKIT_BPCON_WRONG_STATEMENT);
  other.group_size = 0;
  reject(&other, copy, QUORUMKIT_BPCON_INVALID_DRAWING);
  other.group_size = SIZE_MAX;
  reject(&other, copy, QUORUMKIT_BPCON_INVALID_DRAWING);

  other = registry;
  ++other.slot;
  reject(&other, copy, QUORUMKIT_BPCON_WRONG_STATEMENT);
  other.slot = 0;
  reject(&other, copy, QUORUMKIT_BPCON_INVALID_DRAWING);

  other = registry;
  ++other.configuration;
  reject(&other, copy, QUORUMKIT_BPCON_WRONG_STATEMENT);
  other.configuration = 0;
  reject(&other, copy, QUORUMKIT_BPCON_INVALID_DRAWING);

  // Change either key at C, who never signed. A, B and D agreed on
  // the original roster. Both signatures bind them to that roster.
  quorumkit_bpcon_key keys[4];
  memcpy(keys, registry.voters, sizeof(keys));
  other = registry;
  other.voters = keys;
  keys[2].bytes[0] ^= 1;
  reject(&other, copy, QUORUMKIT_BPCON_WRONG_STATEMENT);
  keys[2] = registry.voters[2];
  keys[2].bytes[32] ^= 1;
  reject(&other, copy, QUORUMKIT_BPCON_WRONG_STATEMENT);

  // Sharing just one key between seats also fails enrollment.
  memcpy(keys[2].bytes, keys[1].bytes, 32);
  reject(&other, copy, QUORUMKIT_BPCON_INVALID_DRAWING);
  keys[2] = registry.voters[2];
  memcpy(keys[2].bytes + 32, keys[1].bytes + 32, 1952);
  reject(&other, copy, QUORUMKIT_BPCON_INVALID_DRAWING);
  keys[2] = keys[1];
  reject(&other, copy, QUORUMKIT_BPCON_INVALID_DRAWING);

  other = registry;
  other.voter_count = 3;
  reject(&other, copy, QUORUMKIT_BPCON_INVALID_DRAWING);
  other.voter_count = SIZE_MAX;
  reject(&other, copy, QUORUMKIT_BPCON_INVALID_DRAWING);
}

static void damage(const quorumkit_bpcon_drawing* registry) {
  uint8_t bytes[sizeof(kVotes)];
  memcpy(bytes, kVotes, sizeof(bytes));
  const quorumkit_bpcon_certificate copy = {bytes, sizeof(bytes)};
  quorumkit_bpcon_decision answer = {.round = 17};

  for (size_t i = 0; i < sizeof(bytes); ++i) {
    const quorumkit_bpcon_certificate short_copy = {bytes, i};
    assert(quorumkit_bpcon_v2_verify(registry, short_copy, &answer) != QUORUMKIT_BPCON_VERIFIED);

    bytes[i] ^= 1;
    assert(quorumkit_bpcon_v2_verify(registry, copy, &answer) != QUORUMKIT_BPCON_VERIFIED);
    bytes[i] ^= 1;
  }
  assert(answer.round == 17);

  const size_t pair = 1 + QUORUMKIT_BPCON_SIGNATURE_BYTES;
  const size_t last = sizeof(bytes) - pair;

  // Keep one valid signature and erase the other.
  memset(bytes + last + 1, 0, 64);
  reject(registry, copy, QUORUMKIT_BPCON_BAD_SIGNATURE);
  memcpy(bytes, kVotes, sizeof(bytes));
  memset(bytes + last + 65, 0, 3309);
  reject(registry, copy, QUORUMKIT_BPCON_BAD_SIGNATURE);

  // Copy B's entire signed vote into D's place.
  memcpy(bytes + last, bytes + last - pair, pair);
  reject(registry, copy, QUORUMKIT_BPCON_BAD_SIGNERS);
  bytes[last] = 3;
  reject(registry, copy, QUORUMKIT_BPCON_BAD_SIGNATURE);
  bytes[last] = 4;
  reject(registry, copy, QUORUMKIT_BPCON_BAD_SIGNERS);
  bytes[0] = 2;
  reject(registry, (quorumkit_bpcon_certificate){bytes, last}, QUORUMKIT_BPCON_BAD_SIGNERS);
  puts("Two copies of B: rejected");
}

int main(void) {
  read_book();
  quorumkit_bpcon_key keys[4];
  memcpy(keys, kRoster, sizeof(keys));
  const quorumkit_bpcon_drawing book = {(const uint8_t*)"book", 4, 7, keys, 4, 3};
  const quorumkit_bpcon_certificate copy = {kVotes, sizeof(kVotes)};

  quorumkit_bpcon_decision answer;
  assert(quorumkit_bpcon_v2_verify(&book, copy, &answer) == QUORUMKIT_BPCON_VERIFIED);
  assert(answer.round == 258 && answer.size == 6 && memcmp(answer.value, "Steve", 6) == 0);
  printf("Cover ballot %llu: %s\n", (unsigned long long)answer.round, (const char*)answer.value);

  enrollment(book, copy);
  damage(&book);
  assert(quorumkit_bpcon_v2_verify(&book, copy, NULL) == QUORUMKIT_BPCON_MALFORMED);
  reject(&book, (quorumkit_bpcon_certificate){NULL, 1}, QUORUMKIT_BPCON_MALFORMED);
  reject(&book, (quorumkit_bpcon_certificate){kVotes, SIZE_MAX}, QUORUMKIT_BPCON_MALFORMED);

  // The v1 Go receipt for exactly this proposal has only Ed25519 signatures.
  reject(&book, (quorumkit_bpcon_certificate){kReceipt, sizeof(kReceipt)}, QUORUMKIT_BPCON_MALFORMED);

  // Losing the provider stops the learner and voter before publication.
  assert(EVP_set_default_properties(NULL, "provider=missing") == 1);
  reject(&book, copy, QUORUMKIT_BPCON_UNAVAILABLE);
  quorumkit_bpcon_image image = {.size = 17};
  assert(quorumkit_bpcon_v2_create(&book, 0, &image) == QUORUMKIT_BPCON_VOTER_UNAVAILABLE);
  assert(image.size == 17);
  assert(EVP_set_default_properties(NULL, NULL) == 1);
  assert(quorumkit_bpcon_v2_verify(&book, copy, &answer) == QUORUMKIT_BPCON_VERIFIED);
}
