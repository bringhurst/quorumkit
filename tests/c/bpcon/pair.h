#ifndef QUORUMKIT_TEST_BPCON_PAIR_H
#define QUORUMKIT_TEST_BPCON_PAIR_H

#include <assert.h>
#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <openssl/params.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

// How can we check both signatures against fixture.go? Use its public
// seeds and deterministic signing for this test. A real voter generates
// both keys independently and keeps them private.
enum { kEdKey = 32, kMlKey = 1952, kEdSignature = 64, kMlSignature = 3309 };

typedef struct {
  EVP_PKEY* ed;
  EVP_PKEY* ml;
} TestSigner;

static TestSigner* test_signer(uint8_t seat, uint8_t* public_keys) {
  TestSigner* keys = (TestSigner*)calloc(1, sizeof(*keys));
  assert(keys);

  uint8_t seed[32];
  memset(seed, seat + 1, sizeof(seed));
  keys->ed = EVP_PKEY_new_raw_private_key_ex(NULL, "ED25519", NULL, seed, sizeof(seed));
  assert(keys->ed);

  memset(seed, seat + 129, sizeof(seed));
  OSSL_PARAM params[] = {OSSL_PARAM_octet_string(OSSL_PKEY_PARAM_ML_DSA_SEED, seed, sizeof(seed)), OSSL_PARAM_END};
  EVP_PKEY_CTX* context = EVP_PKEY_CTX_new_from_name(NULL, "ML-DSA-65", NULL);
  assert(context && EVP_PKEY_fromdata_init(context) == 1);
  assert(EVP_PKEY_fromdata(context, &keys->ml, EVP_PKEY_KEYPAIR, params) == 1);
  EVP_PKEY_CTX_free(context);

  size_t size = kEdKey;
  assert(EVP_PKEY_get_raw_public_key(keys->ed, public_keys, &size) == 1 && size == kEdKey);
  size = kMlKey;
  assert(EVP_PKEY_get_raw_public_key(keys->ml, public_keys + kEdKey, &size) == 1 && size == kMlKey);
  return keys;
}

static void free_signer(TestSigner* keys) {
  EVP_PKEY_free(keys->ed);
  EVP_PKEY_free(keys->ml);
  free(keys);
}

static void sign_pair(const TestSigner* keys, const uint8_t* text, size_t length, uint8_t* signature) {
  EVP_MD_CTX* context = EVP_MD_CTX_new();
  assert(context && EVP_DigestSignInit(context, NULL, NULL, NULL, keys->ed) == 1);
  size_t size = kEdSignature;
  assert(EVP_DigestSign(context, signature, &size, text, length) == 1 && size == kEdSignature);

  int deterministic = 1;
  OSSL_PARAM params[] = {OSSL_PARAM_int(OSSL_SIGNATURE_PARAM_DETERMINISTIC, &deterministic), OSSL_PARAM_END};
  assert(EVP_MD_CTX_reset(context) == 1);
  assert(EVP_DigestSignInit_ex(context, NULL, NULL, NULL, NULL, keys->ml, params) == 1);
  size = kMlSignature;
  assert(EVP_DigestSign(context, signature + kEdSignature, &size, text, length) == 1 && size == kMlSignature);
  EVP_MD_CTX_free(context);
}

#endif
