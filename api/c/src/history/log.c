// Present two byte logs to the compiled prefix checker.
#include <lean/lean.h>
#include <stdbool.h>
#include <string.h>

#include "quorumkit/history.h"
#include "quorumkit/runtime.h"

uint8_t quorumkit_lean_log_coverage(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
lean_obj_res quorumkit_lean_log_difference(lean_obj_arg left, lean_obj_arg right);

// Leave space for the Lean array header as well as the bytes or pointers.
// Check both counts before walking either caller-owned array.
static bool valid_records(quorumkit_log_records records) {
  if (records.count && !records.data) {
    return false;
  }

  for (size_t i = 0; i < records.count; ++i) {
    const quorumkit_log_record record = records.data[i];
    if (record.size > LEAN_MAX_SMALL_NAT || (record.size && !record.data)) {
      return false;
    }
  }

  return true;
}

static bool valid(const quorumkit_log_reading* reading) {
  const size_t limit = LEAN_MAX_SMALL_NAT / sizeof(quorumkit_log_record);
  return reading && reading->prior.count <= limit && reading->records.count <= limit - reading->prior.count &&
         valid_records(reading->prior) && valid_records(reading->records);
}

// Preserve record boundaries. For example, ["ab", "c"] and ["a", "bc"]
// conflict at zero even though concatenating their bytes gives the same text.
static void copy_records(lean_object* array, size_t start, quorumkit_log_records records) {
  for (size_t i = 0; i < records.count; ++i) {
    const quorumkit_log_record record = records.data[i];
    lean_object* bytes = lean_alloc_sarray(1, record.size, record.size);
    if (record.size) {
      memcpy(lean_sarray_cptr(bytes), record.data, record.size);
    }

    lean_array_set_core(array, start + i, bytes);
  }
}

static lean_obj_res restore(const quorumkit_log_reading* reading) {
  const size_t total = reading->prior.count + reading->records.count;
  lean_object* array = lean_alloc_array(total, total);
  copy_records(array, 0, reading->prior);
  copy_records(array, reading->prior.count, reading->records);
  return array;
}

quorumkit_log_status quorumkit_check_log(const quorumkit_log_reading* left, const quorumkit_log_reading* right,
                                         uint64_t* offset) {
  if (!offset || !valid(left) || !valid(right)) {
    return QUORUMKIT_LOG_INVALID;
  }

  if (!quorumkit_initialize()) {
    return QUORUMKIT_LOG_UNAVAILABLE;
  }

  switch (quorumkit_lean_log_coverage(left->log, left->base, left->prior.count, right->log, right->base,
                                      right->prior.count)) {
    case 0:
      break;
    case 1:
      *offset = left->base;
      return QUORUMKIT_LOG_NEED_LEFT;
    case 2:
      *offset = right->base;
      return QUORUMKIT_LOG_NEED_RIGHT;
    default:
      return QUORUMKIT_LOG_INVALID;
  }

  // Lean consumes both arrays. A mismatch names a record in each array,
  // so its index fits in size_t. Copy it before releasing the option.
  lean_object* result = quorumkit_lean_log_difference(restore(left), restore(right));
  if (!lean_is_scalar(result)) {
    *offset = lean_usize_of_nat(lean_ctor_get(result, 0));
    lean_dec(result);
    return QUORUMKIT_LOG_CONFLICT;
  }

  const size_t first = left->prior.count + left->records.count;
  const size_t second = right->prior.count + right->records.count;
  *offset = first < second ? first : second;
  return QUORUMKIT_LOG_AGREE;
}
