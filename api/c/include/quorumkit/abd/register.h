#ifndef QUORUMKIT_ABD_REGISTER_H_
#define QUORUMKIT_ABD_REGISTER_H_

#include "quorumkit/abd.h"

#ifdef __cplusplus
extern "C" {
#endif

// Can Bob send his query before he saves its number? A crash could give
// the same number to another read. Save the image first. Then call
// quorumkit_abd_release to get the packets and any answer. See ABD, §4.
typedef struct quorumkit_abd_register quorumkit_abd_register;

#define QUORUMKIT_ABD_ALL_WRITERS UINT64_MAX
#define QUORUMKIT_ABD_MAX_VALUE 65536
#define QUORUMKIT_ABD_MAX_RECORD (2 * QUORUMKIT_ABD_MAX_VALUE + 2 * 255 + 256)

typedef struct {
  const uint8_t* data;  // May be null only for an empty string.
  size_t size;
} quorumkit_abd_bytes;

typedef struct {
  quorumkit_abd_bytes name;  // Fresh register name, 1 to 255 bytes.
  quorumkit_abd_peer peer;
  uint64_t size;              // Majority group of 1 to 64 peers, numbered from zero.
  quorumkit_abd_peer writer;  // Sole writer or QUORUMKIT_ABD_ALL_WRITERS.
  quorumkit_abd_bytes initial;
  quorumkit_abd_bytes encoding;  // Agreed value format, 1 to 255 bytes.
} quorumkit_abd_options;

typedef struct {
  uint64_t generation;  // Zero on output means no save is needed.
  quorumkit_abd_bytes bytes;
} quorumkit_abd_image;

typedef enum { QUORUMKIT_ABD_IDLE, QUORUMKIT_ABD_QUERY, QUORUMKIT_ABD_COPY } quorumkit_abd_phase;
typedef enum { QUORUMKIT_ABD_NO_RESULT, QUORUMKIT_ABD_READ, QUORUMKIT_ABD_WRITTEN } quorumkit_abd_result;

// All request numbers belong to the local peer. Zero means absent.
// A one-door call can start and finish in the same step.
typedef struct {
  quorumkit_abd_tag local;
  quorumkit_abd_phase phase;
  uint64_t pending;
  uint64_t started;
  quorumkit_abd_result result;
  uint64_t completed;
  quorumkit_abd_tag tag;      // The completed call's tag, even if local has moved on.
  quorumkit_abd_bytes value;  // Present on a read. An empty name is valid.
  uint64_t destinations;      // Send the same packet to each set bit, starting at bit zero.
  quorumkit_abd_bytes packet;
} quorumkit_abd_step;

// Use one thread and take exclusive ownership of the store before opening.
// Create only on an empty store. Reopen from its latest complete image.
// Protect the store against rollback. A failed reopen must keep the peer offline.
// All inputs are borrowed for one call. Only OK writes to output pointers.
quorumkit_abd_status quorumkit_abd_create(const quorumkit_abd_options* options, quorumkit_abd_register** handle,
                                          quorumkit_abd_image* save);
quorumkit_abd_status quorumkit_abd_reopen(const quorumkit_abd_options* options, const quorumkit_abd_image* saved,
                                          quorumkit_abd_register** handle, quorumkit_abd_image* save);

// One local call can wait for replies while this peer serves its neighbors.
// Authenticate the sender before receive. Retry sends the same request to
// missing peers. INVALID, BUSY and NOT_WRITER leave the register alone.
// Stop on any other error. An interrupted write can still take effect.
quorumkit_abd_status quorumkit_abd_begin_read(quorumkit_abd_register* handle, quorumkit_abd_image* save);
quorumkit_abd_status quorumkit_abd_begin_write(quorumkit_abd_register* handle, quorumkit_abd_bytes value,
                                               quorumkit_abd_image* save);
quorumkit_abd_status quorumkit_abd_receive(quorumkit_abd_register* handle, quorumkit_abd_peer sender,
                                           quorumkit_abd_bytes packet, quorumkit_abd_image* save);
quorumkit_abd_status quorumkit_abd_retry(quorumkit_abd_register* handle, quorumkit_abd_image* save);

// After each OK, including create and reopen, publish any nonzero generation
// atomically on stable storage. Call release exactly once after success.
// On any doubt close the register and reopen from the surviving image.
// Image, packet and value bytes belong to the handle until the next event
// or close. Copy them before handing work to another thread.
quorumkit_abd_status quorumkit_abd_release(quorumkit_abd_register* handle, quorumkit_abd_step* step);
void quorumkit_abd_close(quorumkit_abd_register* handle);

#ifdef __cplusplus
}
#endif

#endif  // QUORUMKIT_ABD_REGISTER_H_
