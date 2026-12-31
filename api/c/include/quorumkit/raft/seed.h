#ifndef QUORUMKIT_RAFT_SEED_H
#define QUORUMKIT_RAFT_SEED_H

#include "quorumkit/raft/peer.h"

#ifdef __cplusplus
extern "C" {
#endif

// Import an approved application into a new, isolated one-voter group.
// The operator has fenced the lost group and holds the separate ticket.
// Keep clients and automatic effects off through both learner promotions,
// failover and reconciliation. A seed receipt alone cannot release them.
typedef struct quorumkit_raft_seed quorumkit_raft_seed;

typedef enum {
  QUORUMKIT_RAFT_SEED_OK,
  QUORUMKIT_RAFT_SEED_UNAVAILABLE,  // Build with QUORUMKIT_BUILD_BACKUP=ON.
  QUORUMKIT_RAFT_SEED_INVALID,      // Check arguments, thread, identity and call order.
  QUORUMKIT_RAFT_SEED_BUSY,         // Another owner holds the directory.
  QUORUMKIT_RAFT_SEED_FULL,         // Increase workspace capacity or free space.
  QUORUMKIT_RAFT_SEED_REVIEW,       // Inspect the claim, import markers and store. Never reset.
} quorumkit_raft_seed_result;

typedef enum { QUORUMKIT_RAFT_SEED_CREATE = 1, QUORUMKIT_RAFT_SEED_RESUME = 2 } quorumkit_raft_seed_mode;

typedef struct {
  const char* workspace;  // Private directory with the approval and verified book.
  const char* owner;
  uint64_t generation;
  quorumkit_raft_bytes decision;  // 64 bytes from the independent approval ticket.
  const char* group;              // New group, distinct from the source.
  const char* local;              // Approved first voter.
  const char* snapshot_format;
  uint64_t workspace_bytes;
  uint64_t reserve_bytes;
} quorumkit_raft_seed_options;

typedef struct {
  quorumkit_raft_commit_position source;
  quorumkit_raft_commit_position target;
} quorumkit_raft_seed_receipt;

// Use one thread through close. Options are borrowed for open. Only OK
// sets outputs. Each byte view lasts until the next call or close.
// Decode the source and check the saved results before continuing.
quorumkit_raft_seed_result quorumkit_raft_seed_open(const quorumkit_raft_seed_options* options,
                                                    quorumkit_raft_seed** out, quorumkit_raft_bytes* source);

// CREATE requires a fresh target. RESUME requires the same import intent.
// Build privately, then read the new image through ordinary voter recovery.
// Decode it from empty application state and check the saved results again.
quorumkit_raft_seed_result quorumkit_raft_seed_reopen(quorumkit_raft_seed* seed, quorumkit_raft_seed_mode mode,
                                                      quorumkit_raft_bytes* restored);

// Call only after both checks succeed. On OK, open workspace/seed with
// QUORUMKIT_RAFT_REOPEN after closing this import. The receipt's group
// names last until close. An interrupted publication needs inspection.
quorumkit_raft_seed_result quorumkit_raft_seed_publish(quorumkit_raft_seed* seed, quorumkit_raft_seed_receipt* receipt);

// Close once, including on application rejection or error. No call here
// can send a packet, admit a client or contact the archive provider.
void quorumkit_raft_seed_close(quorumkit_raft_seed* seed);

#ifdef __cplusplus
}
#endif

#endif
