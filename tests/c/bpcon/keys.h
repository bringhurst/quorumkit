#ifndef QUORUMKIT_TEST_BPCON_KEYS_H
#define QUORUMKIT_TEST_BPCON_KEYS_H

#include <assert.h>
#include <openssl/evp.h>
#include <stdint.h>
#include <string.h>

#include "quorumkit/bpcon.h"

// Use the same test seeds as the independent Go fixture.
static EVP_PKEY* voter(uint8_t id, quorumkit_bpcon_key* public_key) {
  uint8_t seed[32];
  memset(seed, id + 1, sizeof(seed));
  EVP_PKEY* key = EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519, NULL, seed, sizeof(seed));
  assert(key);

  size_t size = sizeof(public_key->bytes);
  assert(EVP_PKEY_get_raw_public_key(key, public_key->bytes, &size) == 1 && size == 32);
  return key;
}

static void sign_text(EVP_PKEY* key, const uint8_t* message, size_t size, uint8_t* signature) {
  EVP_MD_CTX* context = EVP_MD_CTX_new();
  assert(context && EVP_DigestSignInit(context, NULL, NULL, NULL, key) == 1);

  size_t bytes = 64;
  assert(EVP_DigestSign(context, signature, &bytes, message, size) == 1 && bytes == 64);
  EVP_MD_CTX_free(context);
}

#endif
