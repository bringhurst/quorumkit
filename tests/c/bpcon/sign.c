#include <assert.h>
#include <openssl/evp.h>
#include <stdint.h>
#include <string.h>

#include "pair.h"
#include "quorumkit/bpcon.h"

// Let all 64 voters sign. What if the round and slot use every bit?
// Build the receipt here, independently of the Lean encoder. These
// predictable keys belong only to this test.
static void drawing(uint8_t voters, size_t size, uint8_t kind) {
  uint8_t group[255];
  memset(group, 'M', sizeof(group));
  quorumkit_bpcon_key keys[64];
  TestSigner* private_keys[64];
  for (uint8_t i = 0; i < voters; ++i) {
    private_keys[i] = test_signer(i, keys[i].bytes);
  }
  const quorumkit_bpcon_drawing registry = {group, sizeof(group), UINT64_MAX, keys, voters, UINT64_MAX};

  uint8_t receipt[QUORUMKIT_BPCON_MAX_CERTIFICATE];
  receipt[0] = voters;
  uint8_t* body = receipt + 1;
  memcpy(body, "QuorumKit/BPCon/2/voter/", 24);
  body[24] = kind;
  body[25] = sizeof(group);
  memcpy(body + 26, group, sizeof(group));

  uint8_t* configuration = body + 26 + sizeof(group);
  memset(configuration, 255, 8);
  configuration[8] = voters;

  uint8_t* slot = configuration + 9;
  for (uint8_t i = 0; i < voters; ++i) {
    size_t length = 0;
    assert(EVP_Q_digest(NULL, "SHA3-512", NULL, keys[i].bytes, sizeof(keys[i].bytes), slot, &length) == 1);
    assert(length == 64);
    slot += length;
  }

  memset(slot, 255, 16);
  uint8_t* name = slot + 16;
  memset(name, 42, size);

  // Each voter signs the same body followed by its own number.
  const size_t length = (size_t)(name + size - body);
  uint8_t message[QUORUMKIT_BPCON_MAX_VOTE_TEXT];
  memcpy(message, body, length);
  uint8_t* pair = body + length;
  for (uint8_t i = 0; i < voters; ++i) {
    message[length] = i;
    *pair++ = i;
    sign_pair(private_keys[i], message, length + 1, pair);
    free_signer(private_keys[i]);
    pair += QUORUMKIT_BPCON_SIGNATURE_BYTES;
  }

  const quorumkit_bpcon_certificate certificate = {receipt, (size_t)(pair - receipt)};
  quorumkit_bpcon_decision decision;
  const quorumkit_bpcon_result result = quorumkit_bpcon_v2_verify(&registry, certificate, &decision);
  if (kind == 1) {
    assert(result == QUORUMKIT_BPCON_WRONG_STATEMENT);
    return;
  }

  assert(result == QUORUMKIT_BPCON_VERIFIED);
  assert(decision.round == UINT64_MAX && decision.size == size && memcmp(decision.value, name, size) == 0);
  if (voters == 64) {
    assert(certificate.size == QUORUMKIT_BPCON_MAX_CERTIFICATE);

    // Voter 63 signed beyond the quorum. Check both signatures anyway.
    pair[-1] ^= 1;
    assert(quorumkit_bpcon_v2_verify(&registry, certificate, &decision) == QUORUMKIT_BPCON_BAD_SIGNATURE);
    pair[-1] ^= 1;
    pair[-kMlSignature - 1] ^= 1;
    assert(quorumkit_bpcon_v2_verify(&registry, certificate, &decision) == QUORUMKIT_BPCON_BAD_SIGNATURE);
  }
}

int main(void) {
  drawing(1, 0, 2);
  drawing(4, 64, 1);  // Four genuine approvals give the learner no votes.
  drawing(7, 1, 2);
  drawing(64, 1024, 2);
}
