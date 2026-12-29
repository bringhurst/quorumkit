#include <string.h>

#include "evidence.h"
#include "quorumkit/runtime.h"

// How much of a receipt must we trust to find the name? Only the caller
// knows the expected group and keys. Those lengths fix the offset. Lean
// rebuilds the body from the trusted drawing and the claimed answer.
uint8_t quorumkit_lean_bpcon_decision(lean_obj_arg group, uint64_t configuration, lean_obj_arg keys, uint64_t slot,
                                      uint64_t round, lean_obj_arg command, lean_obj_arg payload, lean_obj_arg signers);

enum {
  // Domain, kind, group length, configuration, key count, slot and ballot.
  kFixed = 24 + 1 + 1 + 8 + 1 + 8 + 8,
  kBodyLimit = kFixed + QUORUMKIT_BPCON_MAX_GROUP + kFingerprint * QUORUMKIT_BPCON_MAX_VOTERS +
      QUORUMKIT_BPCON_MAX_VALUE,
  kPair = 1 + QUORUMKIT_BPCON_SIGNATURE_BYTES,
};

_Static_assert(QUORUMKIT_BPCON_MAX_VOTE_TEXT == kBodyLimit + 1, "Include the voter byte");
_Static_assert(QUORUMKIT_BPCON_MAX_CERTIFICATE == 1 + kBodyLimit + QUORUMKIT_BPCON_MAX_VOTERS * kPair,
               "Count, body and all signatures must fit");

lean_obj_res bpcon_bytes(const void* source, size_t size) {
  lean_object* bytes = lean_alloc_sarray(1, size, size);
  if (size != 0) {
    memcpy(lean_sarray_cptr(bytes), source, size);
  }
  return bytes;
}

quorumkit_bpcon_result quorumkit_bpcon_v2_verify(const quorumkit_bpcon_drawing* expected,
                                                 quorumkit_bpcon_certificate certificate,
                                                 quorumkit_bpcon_decision* decision) {
  Fingerprints roster;
  const quorumkit_bpcon_result enrolled = bpcon_enroll(expected, &roster);
  if (enrolled != QUORUMKIT_BPCON_VERIFIED) {
    return enrolled;
  }

  if (!decision || !certificate.bytes || !certificate.size || certificate.size > QUORUMKIT_BPCON_MAX_CERTIFICATE) {
    return QUORUMKIT_BPCON_MALFORMED;
  }

  const size_t count = certificate.bytes[0];
  if (count > expected->voter_count || count < 2 * (expected->voter_count / 3) + 1) {
    return QUORUMKIT_BPCON_BAD_SIGNERS;
  }

  const size_t keys = kFingerprint * expected->voter_count;
  const size_t header = kFixed + expected->group_size + keys;
  const size_t envelope = 1 + header + count * kPair;
  if (certificate.size < envelope || certificate.size - envelope > QUORUMKIT_BPCON_MAX_VALUE) {
    return QUORUMKIT_BPCON_MALFORMED;
  }

  const size_t size = certificate.size - envelope;
  const size_t body = header + size;
  const uint8_t* pairs = certificate.bytes + 1 + body;
  uint8_t signers[QUORUMKIT_BPCON_MAX_VOTERS];
  for (size_t i = 0; i < count; ++i) {
    signers[i] = pairs[i * kPair];
    if (signers[i] >= expected->voter_count || (i && signers[i] <= signers[i - 1])) {
      return QUORUMKIT_BPCON_BAD_SIGNERS;
    }
  }

  uint8_t message[kBodyLimit + 1];
  memcpy(message, certificate.bytes + 1, body);

  uint64_t round = 0;
  for (size_t i = header - 8; i < header; ++i) {
    round = (round << 8) | message[i];
  }

  if (!quorumkit_initialize()) {
    return QUORUMKIT_BPCON_UNAVAILABLE;
  }

  if (!quorumkit_lean_bpcon_decision(bpcon_bytes(expected->group, expected->group_size), expected->configuration,
                                     bpcon_bytes(roster.bytes, keys), expected->slot, round,
                                     bpcon_bytes(message + header, size), bpcon_bytes(message, body),
                                     bpcon_bytes(signers, count))) {
    return QUORUMKIT_BPCON_WRONG_STATEMENT;
  }

  for (size_t i = 0; i < count; ++i) {
    message[body] = signers[i];
    const quorumkit_bpcon_result result =
        bpcon_signature(&expected->voters[signers[i]], message, body + 1, pairs + i * kPair + 1);
    if (result != QUORUMKIT_BPCON_VERIFIED) {
      return result;
    }
  }

  // Signatures.learned now applies. Return only the bytes we checked.
  *decision = (quorumkit_bpcon_decision){.round = round, .size = size};
  memcpy(decision->value, message + header, size);
  return QUORUMKIT_BPCON_VERIFIED;
}
