// Check a numbered recording through the same rule as the Lean examples.
#include <lean/lean.h>
#include <string.h>

#include "quorumkit/history.h"
#include "quorumkit/runtime.h"

lean_obj_res quorumkit_lean_check_history(lean_obj_arg input);

static void describe(char* message, size_t capacity, const char* text) {
  if (capacity) {
    const size_t length = strlen(text);
    const size_t count = length < capacity ? length : capacity - 1;
    memcpy(message, text, count);
    message[count] = '\0';
  }
}

quorumkit_history_status quorumkit_check_history(const uint8_t* data, size_t size, char* message, size_t capacity) {
  if (capacity && !message) {
    return QUORUMKIT_HISTORY_INVALID;
  }
  if ((size && !data) || size > LEAN_MAX_SMALL_NAT) {
    describe(message, capacity, "invalid input buffer");
    return QUORUMKIT_HISTORY_INVALID;
  }

  if (!quorumkit_initialize()) {
    describe(message, capacity, "could not start the Lean runtime");
    return QUORUMKIT_HISTORY_UNAVAILABLE;
  }

  // Pass a byte array so an embedded zero cannot cut off the last event.
  lean_object* input = lean_alloc_sarray(1, size, size);
  if (size) {
    memcpy(lean_sarray_cptr(input), data, size);
  }

  lean_object* result = quorumkit_lean_check_history(input);
  const quorumkit_history_status status = (quorumkit_history_status)lean_unbox(lean_ctor_get(result, 0));
  describe(message, capacity, lean_string_cstr(lean_ctor_get(result, 1)));
  lean_dec(result);
  return status;
}
