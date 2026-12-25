#include <lean/lean.h>
#include <openssl/evp.h>
#include <stdbool.h>
#include <string.h>

#include "quorumkit/bpcon.h"
#include "quorumkit/runtime.h"

// How much of a receipt must we trust to find the name? Only the shop
// knows the expected group and keys. Those lengths fix the offset. Lean
// rebuilds the body from the trusted drawing and the claimed answer.
uint8_t quorumkit_lean_bpcon_decision(lean_obj_arg group, uint64_t configuration, lean_obj_arg keys, uint64_t slot,
                                      uint64_t round, lean_obj_arg command, lean_obj_arg payload, lean_obj_arg signers);

enum {
  // Domain, kind, group length, configuration, key count, slot and ballot.
  kFixed = 24 + 1 + 1 + 8 + 1 + 8 + 8,
  kBodyLimit = kFixed + QUORUMKIT_BPCON_MAX_GROUP + 32 * QUORUMKIT_BPCON_MAX_VOTERS + QUORUMKIT_BPCON_MAX_VALUE,
  kSignature = 64,
  kPair = 1 + kSignature,
};

_Static_assert(sizeof(quorumkit_bpcon_key) == 32, "The key list has no padding");
_Static_assert(QUORUMKIT_BPCON_MAX_CERTIFICATE == 1 + kBodyLimit + QUORUMKIT_BPCON_MAX_VOTERS * kPair,
               "Count, body and all signatures must fit");

static bool valid(const quorumkit_bpcon_drawing* d) {
  if (!d || !d->group || d->group_size == 0 || d->group_size > QUORUMKIT_BPCON_MAX_GROUP || !d->configuration ||
      !d->slot || !d->voters || d->voter_count > QUORUMKIT_BPCON_MAX_VOTERS || d->voter_count % 3 != 1) {
    return false;
  }

  // A second seat for one key would let one voter sign twice.
  for (size_t i = 0; i < d->voter_count; ++i) {
    for (size_t j = 0; j < i; ++j) {
      if (!memcmp(&d->voters[i], &d->voters[j], sizeof(quorumkit_bpcon_key))) {
        return false;
      }
    }
  }
  return true;
}

static lean_obj_res copy_bytes(const void* source, size_t size) {
  lean_object* bytes = lean_alloc_sarray(1, size, size);
  if (size != 0) {
    memcpy(lean_sarray_cptr(bytes), source, size);
  }
  return bytes;
}

// Ed25519 verifies the whole message in one call. Select the voter's
// public key from the trusted roster.
static quorumkit_bpcon_result signature(const quorumkit_bpcon_key* voter, const uint8_t* message, size_t size,
                                        const uint8_t* proof) {
  EVP_PKEY* key = EVP_PKEY_new_raw_public_key(EVP_PKEY_ED25519, NULL, voter->bytes, sizeof(voter->bytes));
  EVP_MD_CTX* context = EVP_MD_CTX_new();
  quorumkit_bpcon_result result = QUORUMKIT_BPCON_UNAVAILABLE;

  if (key && context && EVP_DigestVerifyInit(context, NULL, NULL, NULL, key) == 1) {
    const int ok = EVP_DigestVerify(context, proof, kSignature, message, size);
    if (ok == 1) {
      result = QUORUMKIT_BPCON_VERIFIED;
    } else if (ok == 0) {
      result = QUORUMKIT_BPCON_BAD_SIGNATURE;
    }
  }

  EVP_MD_CTX_free(context);
  EVP_PKEY_free(key);
  return result;
}

quorumkit_bpcon_result quorumkit_bpcon_verify(const quorumkit_bpcon_drawing* expected,
                                              quorumkit_bpcon_certificate certificate,
                                              quorumkit_bpcon_decision* decision) {
  if (!valid(expected)) {
    return QUORUMKIT_BPCON_INVALID_DRAWING;
  }
  if (!decision || !certificate.bytes || !certificate.size || certificate.size > QUORUMKIT_BPCON_MAX_CERTIFICATE) {
    return QUORUMKIT_BPCON_MALFORMED;
  }

  const size_t count = certificate.bytes[0];
  if (count > expected->voter_count || count < 2 * (expected->voter_count / 3) + 1) {
    return QUORUMKIT_BPCON_BAD_SIGNERS;
  }

  const size_t keys = sizeof(quorumkit_bpcon_key) * expected->voter_count;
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

  if (!quorumkit_lean_bpcon_decision(copy_bytes(expected->group, expected->group_size), expected->configuration,
                                     copy_bytes(expected->voters, keys), expected->slot, round,
                                     copy_bytes(message + header, size), copy_bytes(message, body),
                                     copy_bytes(signers, count))) {
    return QUORUMKIT_BPCON_WRONG_STATEMENT;
  }

  for (size_t i = 0; i < count; ++i) {
    message[body] = signers[i];
    const quorumkit_bpcon_result result =
        signature(&expected->voters[signers[i]], message, body + 1, pairs + i * kPair + 1);
    if (result != QUORUMKIT_BPCON_VERIFIED) {
      return result;
    }
  }

  // Signatures.learned now applies. Return only the bytes we checked.
  *decision = (quorumkit_bpcon_decision){.round = round, .size = size};
  memcpy(decision->value, message + header, size);
  return QUORUMKIT_BPCON_VERIFIED;
}
