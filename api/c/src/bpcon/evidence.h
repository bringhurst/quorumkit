#ifndef QUORUMKIT_BPCON_EVIDENCE_H
#define QUORUMKIT_BPCON_EVIDENCE_H

#include <lean/lean.h>
#include <stdbool.h>

#include "quorumkit/bpcon.h"

// Voters and learners use the same enrollment checks and authenticate
// the exact bytes they pass to Lean.
enum { kFingerprint = 64 };

typedef struct {
  uint8_t bytes[kFingerprint * QUORUMKIT_BPCON_MAX_VOTERS];
} Fingerprints;

quorumkit_bpcon_result bpcon_enroll(const quorumkit_bpcon_drawing* drawing, Fingerprints* roster);
lean_obj_res bpcon_bytes(const void* source, size_t size);
quorumkit_bpcon_result bpcon_signature(const quorumkit_bpcon_key* voter, const uint8_t* message, size_t size,
                                       const uint8_t* proof);

#endif
