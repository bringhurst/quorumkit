#ifndef QUORUMKIT_BPCON_H
#define QUORUMKIT_BPCON_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// A, B and D signed for Steve. Can Bo use those signatures on Mars?
// Take the expected drawing from the shop's trusted records. Only the
// receipt comes from the cashier. See Byzantizing Paxos by Refinement,
// sections 5 and 6.1, for the rule for learning a decision from votes.
#define QUORUMKIT_BPCON_MAX_VOTERS 64
#define QUORUMKIT_BPCON_MAX_GROUP 255
#define QUORUMKIT_BPCON_MAX_VALUE 1024
#define QUORUMKIT_BPCON_MAX_CERTIFICATE 7539

typedef struct {
  uint8_t bytes[32];  // Ed25519 public key, RFC 8032 section 5.1.
} quorumkit_bpcon_key;

// Enroll 3f + 1 distinct, valid keys from trusted sources. Number the
// voters from zero in this order. At most f may be faulty throughout
// this drawing. Each honest voter owns one key and saves before signing.
// Each group, configuration and slot identifies one independent drawing.
typedef struct {
  const uint8_t* group;
  size_t group_size;  // 1 to 255 bytes.
  uint64_t configuration;
  const quorumkit_bpcon_key* voters;
  size_t voter_count;
  uint64_t slot;  // Both configuration and slot start at one.
} quorumkit_bpcon_drawing;

// Untrusted bytes: one signer count byte, the common vote body, then
// (voter byte, 64-byte signature) pairs in increasing voter order.
// Each voter signs the body followed by its own voter byte.
typedef struct {
  const uint8_t* bytes;
  size_t size;
} quorumkit_bpcon_certificate;

typedef struct {
  uint64_t round;
  size_t size;
  uint8_t value[QUORUMKIT_BPCON_MAX_VALUE];
} quorumkit_bpcon_decision;

typedef enum {
  QUORUMKIT_BPCON_VERIFIED,
  QUORUMKIT_BPCON_INVALID_DRAWING,
  QUORUMKIT_BPCON_MALFORMED,
  QUORUMKIT_BPCON_WRONG_STATEMENT,
  QUORUMKIT_BPCON_BAD_SIGNERS,
  QUORUMKIT_BPCON_BAD_SIGNATURE,
  QUORUMKIT_BPCON_UNAVAILABLE
} quorumkit_bpcon_result;

// Verify one decision offline. Keep all inputs unchanged during this
// call. The verifier borrows them only until it returns. On success it
// copies the ballot and winning value to *decision. A rejection leaves
// *decision alone. The receipt says nothing about applying the value.
quorumkit_bpcon_result quorumkit_bpcon_verify(const quorumkit_bpcon_drawing* expected,
                                              quorumkit_bpcon_certificate certificate,
                                              quorumkit_bpcon_decision* decision);

#ifdef __cplusplus
}
#endif

#endif
