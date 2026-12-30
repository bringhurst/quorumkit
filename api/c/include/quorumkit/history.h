// Compare committed records from one log without starting any replicas.
#ifndef QUORUMKIT_HISTORY_H_
#define QUORUMKIT_HISTORY_H_

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// One record can contain any bytes, including no bytes. A null pointer
// requires a zero size. Empty records still take one offset each.
typedef struct {
  const uint8_t* data;
  size_t size;
} quorumkit_log_record;

typedef struct {
  const quorumkit_log_record* data;
  size_t count;
} quorumkit_log_records;

// Offsets count records from zero in one log. A reading starts at base.
// After compaction, provide this reader's trusted prefix [0, base) or
// leave it empty to find out which evidence is missing. Never fill the
// gap from the reading being compared. Reader IDs label the observations.
typedef struct {
  uint64_t log;
  uint64_t reader;
  uint64_t base;
  quorumkit_log_records prior;
  quorumkit_log_records records;
} quorumkit_log_reading;

typedef enum {
  QUORUMKIT_LOG_AGREE,
  QUORUMKIT_LOG_CONFLICT,
  QUORUMKIT_LOG_NEED_LEFT,
  QUORUMKIT_LOG_NEED_RIGHT,
  QUORUMKIT_LOG_INVALID,
  QUORUMKIT_LOG_UNAVAILABLE
} quorumkit_log_status;

// Borrow all inputs for this call. Each nonempty array needs a data
// pointer. On agreement, *offset is the length of the shared prefix.
// A conflict gives the first differing offset. NEED_LEFT and NEED_RIGHT
// give the required prefix length, checking the left input first. Invalid
// inputs (including different log IDs) and runtime errors leave *offset
// alone. Agreement says nothing about how current either reading was.
quorumkit_log_status quorumkit_check_log(const quorumkit_log_reading* left, const quorumkit_log_reading* right,
                                         uint64_t* offset);

typedef enum {
  QUORUMKIT_HISTORY_OK,
  QUORUMKIT_HISTORY_CONFLICT,
  QUORUMKIT_HISTORY_INCOMPLETE,
  QUORUMKIT_HISTORY_INVALID,
  QUORUMKIT_HISTORY_UNAVAILABLE
} quorumkit_history_status;

// Check a numbered append, ownership or repair recording. Borrow size UTF-8 bytes
// from data for the call. A null pointer requires a zero size. The optional
// message buffer gets at most capacity - 1 bytes followed by a zero byte.
// Pass capacity zero to omit the message. The status never depends on how
// much of the diagnostic fits. A missing event means incomplete evidence.
quorumkit_history_status quorumkit_check_history(const uint8_t* data, size_t size, char* message, size_t capacity);

#ifdef __cplusplus
}
#endif

#endif
