#include <openssl/evp.h>
#include <string.h>

#include "evidence.h"

// Can A and B share one of their two keys? Give each seat a distinct
// key for each algorithm. Hash both keys into one name for the seat.
// A signature covers all the names, including voters who stayed home.
enum { kEdKey = 32, kMlKey = 1952, kEdSignature = 64, kMlSignature = 3309 };

_Static_assert(sizeof(quorumkit_bpcon_key) == kEdKey + kMlKey, "Hash just the two public keys");
_Static_assert(QUORUMKIT_BPCON_SIGNATURE_BYTES == kEdSignature + kMlSignature, "Check both signatures");

quorumkit_bpcon_result bpcon_enroll(const quorumkit_bpcon_drawing* d, Fingerprints* roster) {
  if (!d || !d->group || d->group_size == 0 || d->group_size > QUORUMKIT_BPCON_MAX_GROUP || !d->configuration ||
      !d->slot || !d->voters || d->voter_count > QUORUMKIT_BPCON_MAX_VOTERS || d->voter_count % 3 != 1) {
    return QUORUMKIT_BPCON_INVALID_DRAWING;
  }

  for (size_t i = 0; i < d->voter_count; ++i) {
    const uint8_t* pair = d->voters[i].bytes;
    uint8_t* label = roster->bytes + i * kFingerprint;
    size_t size = 0;
    if (EVP_Q_digest(NULL, "SHA3-512", NULL, pair, kEdKey + kMlKey, label, &size) != 1 || size != kFingerprint) {
      return QUORUMKIT_BPCON_UNAVAILABLE;
    }

    for (size_t j = 0; j < i; ++j) {
      const uint8_t* other = d->voters[j].bytes;
      if (!memcmp(pair, other, kEdKey) || !memcmp(pair + kEdKey, other + kEdKey, kMlKey) ||
          !memcmp(label, roster->bytes + j * kFingerprint, kFingerprint)) {
        return QUORUMKIT_BPCON_INVALID_DRAWING;
      }
    }
  }
  return QUORUMKIT_BPCON_VERIFIED;
}

// Use the one-shot interface for pure Ed25519 and pure ML-DSA with
// an empty context. Leave key import and verification to the provider.
static quorumkit_bpcon_result verify(const char* algorithm, const uint8_t* bytes, size_t length, const uint8_t* text,
                                     size_t size, const uint8_t* signature, size_t signature_size) {
  EVP_PKEY* key = EVP_PKEY_new_raw_public_key_ex(NULL, algorithm, NULL, bytes, length);
  EVP_MD_CTX* context = EVP_MD_CTX_new();
  quorumkit_bpcon_result result = QUORUMKIT_BPCON_UNAVAILABLE;

  if (key && context && EVP_DigestVerifyInit(context, NULL, NULL, NULL, key) == 1) {
    const int ok = EVP_DigestVerify(context, signature, signature_size, text, size);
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

quorumkit_bpcon_result bpcon_signature(const quorumkit_bpcon_key* voter, const uint8_t* message, size_t size,
                                       const uint8_t* proof) {
  const quorumkit_bpcon_result first = verify("ED25519", voter->bytes, kEdKey, message, size, proof, kEdSignature);
  if (first != QUORUMKIT_BPCON_VERIFIED) {
    return first;
  }

  return verify("ML-DSA-65", voter->bytes + kEdKey, kMlKey, message, size, proof + kEdSignature, kMlSignature);
}
