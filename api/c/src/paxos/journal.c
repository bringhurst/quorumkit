#include <lean/lean.h>

#include "quorumkit/paxos.h"
#include "quorumkit/runtime.h"

// Can the next vote stay in this segment? Lean computes all three
// fields together. History.plan_save checks that each fits in 64 bits.
uint8_t quorumkit_lean_paxos_cursor_valid(uint64_t base, uint64_t sequence, uint64_t bytes);
lean_obj_res quorumkit_lean_paxos_plan_save(uint64_t base, uint64_t sequence, uint64_t bytes, uint64_t size);

bool quorumkit_paxos_cursor_valid(quorumkit_paxos_cursor cursor) {
  return quorumkit_initialize() && quorumkit_lean_paxos_cursor_valid(cursor.base, cursor.sequence, cursor.bytes);
}

bool quorumkit_paxos_plan_save(quorumkit_paxos_cursor current, uint64_t batch_bytes, quorumkit_paxos_cursor* next) {
  if (!next || !quorumkit_initialize()) {
    return false;
  }

  lean_object* fields = quorumkit_lean_paxos_plan_save(current.base, current.sequence, current.bytes, batch_bytes);
  if (lean_array_size(fields) != 3) {
    lean_dec(fields);
    return false;
  }

  *next = (quorumkit_paxos_cursor){.base = lean_unbox_uint64(lean_array_get_core(fields, 0)),
                                   .sequence = lean_unbox_uint64(lean_array_get_core(fields, 1)),
                                   .bytes = lean_unbox_uint64(lean_array_get_core(fields, 2))};
  lean_dec(fields);
  return true;
}
