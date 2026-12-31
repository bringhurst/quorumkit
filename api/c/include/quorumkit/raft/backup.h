#ifndef QUORUMKIT_RAFT_BACKUP_H
#define QUORUMKIT_RAFT_BACKUP_H

#include "quorumkit/raft/peer.h"

#ifdef __cplusplus
extern "C" {
#endif

// Which version of the book did the worker select? Reserve the private
// queue first, pin one published image on the voter thread and finish
// the local copy on the worker. A ready job has no remote receipt yet.
typedef struct quorumkit_raft_export quorumkit_raft_export;

typedef enum {
  QUORUMKIT_RAFT_EXPORT_OK,
  QUORUMKIT_RAFT_EXPORT_UNAVAILABLE,  // Build with QUORUMKIT_BUILD_BACKUP=ON.
  QUORUMKIT_RAFT_EXPORT_INVALID,      // Check the source, arguments and job phase.
  QUORUMKIT_RAFT_EXPORT_BUSY,         // The queue has an owner or the voter needs a drain.
  QUORUMKIT_RAFT_EXPORT_FULL,         // The queue or volume reserve would be exceeded.
  QUORUMKIT_RAFT_EXPORT_NOT_READY,    // No published image covers the requested index.
  QUORUMKIT_RAFT_EXPORT_EXISTS,       // Inspect the original job. Never reuse the name.
  QUORUMKIT_RAFT_EXPORT_IO_ERROR,     // Inspect the queue before deciding whether to retry.
  QUORUMKIT_RAFT_EXPORT_STOPPED       // Close the voter. Its published image could not be checked.
} quorumkit_raft_export_result;

typedef struct {
  const char* spool;     // Existing private directory outside the voter store.
  const char* instance;  // Enrolled group lifetime. A replacement gets a new instance.
  const char* job;       // Fresh name in this queue.
  const char* group;
  const char* snapshot_format;
  uint64_t minimum_index;  // Inclusive. Zero selects any published cut.
  uint64_t queue_bytes;
  uint64_t reserve_bytes;  // Space left for other writes on the volume.
} quorumkit_raft_export_options;

// Use 1 to 128 lowercase ASCII letters, digits, hyphens or underscores
// for the instance and job. All inputs are borrowed for the call. Give
// the job one owner at a time. Only OK writes an output parameter.
quorumkit_raft_export_result quorumkit_raft_export_reserve(const quorumkit_raft_export_options* options,
                                                           quorumkit_raft_export** out);

// Call on the voter owner after draining application work. The caller
// checks the instance against its enrollment. A successful job now owns
// the selected bytes and can outlive the voter. Close on NOT_READY.
quorumkit_raft_export_result quorumkit_raft_peer_pin(quorumkit_raft_peer* peer, quorumkit_raft_export* job,
                                                     quorumkit_raft_log_position* cut);

// OK means the local ready marker and image have reached disk. A failure
// can leave private files. No voter calls or provider I/O run here.
quorumkit_raft_export_result quorumkit_raft_export_finish(quorumkit_raft_export* job);

// Close once, including on error or cancellation. Never race another call.
void quorumkit_raft_export_close(quorumkit_raft_export* job);

#ifdef __cplusplus
}
#endif

#endif
