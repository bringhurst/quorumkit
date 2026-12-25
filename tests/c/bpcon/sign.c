#include <assert.h>
#include <openssl/evp.h>
#include <stdint.h>
#include <string.h>

#include "quorumkit/bpcon.h"

// Let all 64 voters sign. What if the round and slot use every bit?
// Build the receipt here, independently of the Lean encoder. These
// predictable keys belong only to this test.
static EVP_PKEY* voter(uint8_t id, quorumkit_bpcon_key* public_key) {
  uint8_t seed[32];
  memset(seed, id + 1, sizeof(seed));
  EVP_PKEY* key = EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519, NULL, seed, sizeof(seed));
  assert(key);

  size_t size = sizeof(public_key->bytes);
  assert(EVP_PKEY_get_raw_public_key(key, public_key->bytes, &size) == 1 && size == 32);
  return key;
}

static void sign_vote(EVP_PKEY* key, const uint8_t* message, size_t size, uint8_t* signature) {
  EVP_MD_CTX* context = EVP_MD_CTX_new();
  assert(context && EVP_DigestSignInit(context, NULL, NULL, NULL, key) == 1);

  size_t bytes = 64;
  assert(EVP_DigestSign(context, signature, &bytes, message, size) == 1 && bytes == 64);
  EVP_MD_CTX_free(context);
}

static void drawing(uint8_t voters, size_t size, uint8_t kind) {
  uint8_t group[255];
  memset(group, 'M', sizeof(group));
  quorumkit_bpcon_key keys[64];
  EVP_PKEY* private_keys[64];
  for (uint8_t i = 0; i < voters; ++i) {
    private_keys[i] = voter(i, &keys[i]);
  }
  const quorumkit_bpcon_drawing shop = {group, sizeof(group), UINT64_MAX, keys, voters, UINT64_MAX};

  uint8_t receipt[QUORUMKIT_BPCON_MAX_CERTIFICATE];
  receipt[0] = voters;
  uint8_t* body = receipt + 1;
  memcpy(body, "QuorumKit/BPCon/1/voter/", 24);
  body[24] = kind;
  body[25] = sizeof(group);
  memcpy(body + 26, group, sizeof(group));

  uint8_t* configuration = body + 26 + sizeof(group);
  memset(configuration, 255, 8);
  configuration[8] = voters;
  memcpy(configuration + 9, keys, voters * 32);

  uint8_t* slot = configuration + 9 + voters * 32;
  memset(slot, 255, 16);
  uint8_t* name = slot + 16;
  memset(name, 42, size);

  // Each voter signs the same body followed by its own number.
  const size_t length = (size_t)(name + size - body);
  uint8_t message[QUORUMKIT_BPCON_MAX_CERTIFICATE];
  memcpy(message, body, length);
  uint8_t* pair = body + length;
  for (uint8_t i = 0; i < voters; ++i) {
    message[length] = i;
    *pair++ = i;
    sign_vote(private_keys[i], message, length + 1, pair);
    EVP_PKEY_free(private_keys[i]);
    pair += 64;
  }

  const quorumkit_bpcon_certificate certificate = {receipt, (size_t)(pair - receipt)};
  quorumkit_bpcon_decision decision;
  const quorumkit_bpcon_result result = quorumkit_bpcon_verify(&shop, certificate, &decision);
  if (kind == 1) {
    assert(result == QUORUMKIT_BPCON_WRONG_STATEMENT);
    return;
  }

  assert(result == QUORUMKIT_BPCON_VERIFIED);
  assert(decision.round == UINT64_MAX && decision.size == size && memcmp(decision.value, name, size) == 0);
  if (voters == 64) {
    assert(certificate.size == QUORUMKIT_BPCON_MAX_CERTIFICATE);
  }
}

int main(void) {
  drawing(1, 0, 2);
  drawing(4, 64, 1);  // Four genuine approvals give the learner no votes.
  drawing(7, 1, 2);
  drawing(64, 1024, 2);
}
