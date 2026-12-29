#ifndef QUORUMKIT_BPCON_H
#define QUORUMKIT_BPCON_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// A, B and D signed for Steve. Can Bob reuse those signatures on a postcard?
// Take the expected drawing from the Registry's trusted records. Only the
// receipt comes from the clerk. See Byzantizing Paxos by Refinement,
// sections 5 and 6.1, for the rule for learning a decision from votes.
#define QUORUMKIT_BPCON_MAX_VOTERS 64
#define QUORUMKIT_BPCON_MAX_GROUP 255
#define QUORUMKIT_BPCON_MAX_VALUE 1024
#define QUORUMKIT_BPCON_MAX_CERTIFICATE 221363
#define QUORUMKIT_BPCON_MAX_IMAGE 21983
#define QUORUMKIT_BPCON_MAX_TEXT 21982
#define QUORUMKIT_BPCON_MAX_VOTE_TEXT 5427
#define QUORUMKIT_BPCON_KEY_BYTES (32 + 1952)
#define QUORUMKIT_BPCON_SIGNATURE_BYTES (64 + 3309)

// Raw Ed25519 public key followed by the raw ML-DSA-65 public key.
// See RFC 8032 section 5.1 and FIPS 204 table 2. Each signed statement
// includes the SHA3-512 fingerprint of every such pair in voter order.
typedef struct {
  uint8_t bytes[QUORUMKIT_BPCON_KEY_BYTES];
} quorumkit_bpcon_key;

// Enroll 3f + 1 voters. Check ownership and validity of both keys.
// Neither key may appear at another seat. Number the voters from zero.
// At most f may be faulty throughout this drawing. Each honest voter
// saves before signing with its two independent keys.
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
// (voter byte, signature pair) records in increasing voter order.
// Each voter signs the body followed by its own voter byte with both
// keys. Send the 64-byte Ed25519 signature first, then the 3,309-byte
// ML-DSA-65 signature. Use pure ML-DSA with an empty context.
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
quorumkit_bpcon_result quorumkit_bpcon_v2_verify(const quorumkit_bpcon_drawing* expected,
                                                 quorumkit_bpcon_certificate certificate,
                                                 quorumkit_bpcon_decision* decision);

// What must a voter save before it signs? Each successful step gives
// the host one complete replacement and the exact text to sign. Publish
// the image first. A failed save stops the voter. Keep one writer per
// signing identity and refuse to reopen if the latest image is in doubt.
// See Lamport, sections 5 and 6.1. Limit each drawing to 16 names.
typedef struct {
  size_t size;
  uint8_t bytes[QUORUMKIT_BPCON_MAX_IMAGE];
} quorumkit_bpcon_image;

typedef struct {
  const quorumkit_bpcon_drawing* drawing;
  uint8_t peer;
  const quorumkit_bpcon_image* saved;
} quorumkit_bpcon_voter;

// A zero round means the voter has no record of that action.
typedef struct {
  uint64_t floor;
  uint64_t last_approval;
  uint64_t last_vote;
  size_t approval_count;
} quorumkit_bpcon_status;

typedef struct {
  quorumkit_bpcon_image image;
  size_t size;
  uint8_t text[QUORUMKIT_BPCON_MAX_TEXT];  // Includes the local voter byte.
} quorumkit_bpcon_save;

typedef struct {
  uint64_t round;
  const uint8_t* value;
  size_t size;
} quorumkit_bpcon_proposal;

// One 1b. Keep each voter's full answer with both signatures.
typedef struct {
  const uint8_t* text;
  size_t size;
  uint8_t signature[QUORUMKIT_BPCON_SIGNATURE_BYTES];
} quorumkit_bpcon_report;

// One 2av. Each signature covers the proposed drawing, ballot and
// value in the approval format, followed by the signer's voter byte.
typedef struct {
  uint8_t peer;
  uint8_t signature[QUORUMKIT_BPCON_SIGNATURE_BYTES];
} quorumkit_bpcon_approval;

typedef enum {
  QUORUMKIT_BPCON_READY,
  QUORUMKIT_BPCON_INVALID_INPUT,
  QUORUMKIT_BPCON_INVALID_IMAGE,
  QUORUMKIT_BPCON_INVALID_EVIDENCE,
  QUORUMKIT_BPCON_REFUSED,
  QUORUMKIT_BPCON_VOTER_UNAVAILABLE
} quorumkit_bpcon_action;

// The host owns the output. Only READY changes it. Keep all inputs
// unchanged during the call. No pointer survives the call. Create an
// image only for a new identity in this drawing. Never recreate a lost
// image for a voter that may already have signed.
quorumkit_bpcon_action quorumkit_bpcon_v2_create(const quorumkit_bpcon_drawing* drawing, uint8_t peer,
                                                 quorumkit_bpcon_image* image);

// Check the image against the drawing and voter. The store must check
// freshness. An image alone cannot tell us about a later save.
quorumkit_bpcon_action quorumkit_bpcon_v2_reopen(quorumkit_bpcon_voter voter, quorumkit_bpcon_status* status);

// Promise a higher round and stage a 1b report.
quorumkit_bpcon_action quorumkit_bpcon_v2_prepare(quorumkit_bpcon_voter voter, uint64_t round,
                                                  quorumkit_bpcon_save* save);

// Authenticate the application proposal before calling. Pass zero for
// prior to ask for blank votes or a positive prior ballot for BP3c.
// A successful call stages a 2av approval.
quorumkit_bpcon_action quorumkit_bpcon_v2_approve(quorumkit_bpcon_voter voter, quorumkit_bpcon_proposal proposal,
                                                  uint64_t prior, const quorumkit_bpcon_report* reports, size_t count,
                                                  quorumkit_bpcon_save* save);

// List matching 2av approvals in increasing voter order. A successful
// call stages a 2b vote. Only a quorum of votes can settle the drawing.
quorumkit_bpcon_action quorumkit_bpcon_v2_cast(quorumkit_bpcon_voter voter, quorumkit_bpcon_proposal proposal,
                                               const quorumkit_bpcon_approval* approvals, size_t count,
                                               quorumkit_bpcon_save* save);

#ifdef __cplusplus
}
#endif

#endif
