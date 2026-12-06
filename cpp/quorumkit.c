#include "quorumkit.h"

#include <lean/lean.h>
#include <stdlib.h>

// Native exports from the pinned Lean toolchain. Object arguments are owned.
lean_obj_res initialize_quorumkit_QuorumKit(uint8_t builtin);
lean_obj_res quorumkit_lean_create(uint64_t term, uint8_t has_vote, uint64_t voted_for, uint64_t last_log_term,
                                   uint64_t last_log_index);
lean_obj_res quorumkit_lean_request_vote(lean_obj_arg state, uint64_t term, uint64_t candidate, uint64_t last_log_term,
                                         uint64_t last_log_index);
lean_obj_res quorumkit_lean_result_state(lean_obj_arg result);
uint8_t quorumkit_lean_result_granted(lean_obj_arg result);
uint64_t quorumkit_lean_state_term(lean_obj_arg state);
uint8_t quorumkit_lean_state_has_vote(lean_obj_arg state);
uint64_t quorumkit_lean_state_voted_for(lean_obj_arg state);

struct quorumkit_replica {
  lean_object* state;
};

static bool init_attempted;
static bool initialized;

static lean_obj_arg copy_ref(lean_object* object) {
  lean_inc(object);
  return object;
}

bool quorumkit_initialize(void) {
  if (init_attempted) {
    return initialized;
  }

  init_attempted = true;
  lean_object* result = initialize_quorumkit_QuorumKit(1);
  if (lean_io_result_is_error(result)) {
    lean_io_result_show_error(result);
    lean_dec(result);
    return false;
  }

  lean_dec(result);
  lean_io_mark_end_initialization();
  initialized = true;
  return true;
}

quorumkit_replica* quorumkit_replica_create(quorumkit_hard_state hard_state, quorumkit_log_position last_log) {
  if (!initialized) {
    return NULL;
  }

  quorumkit_replica* replica = malloc(sizeof(*replica));
  if (replica == NULL) {
    return NULL;
  }

  replica->state =
      quorumkit_lean_create(hard_state.term, hard_state.has_vote, hard_state.voted_for, last_log.term, last_log.index);
  return replica;
}

void quorumkit_replica_destroy(quorumkit_replica* replica) {
  if (replica != NULL) {
    lean_dec(replica->state);
    free(replica);
  }
}

quorumkit_vote_result quorumkit_request_vote(quorumkit_replica* replica, quorumkit_vote_request request) {
  lean_object* result = quorumkit_lean_request_vote(replica->state, request.term, request.candidate,
                                                    request.last_log.term, request.last_log.index);
  bool granted = quorumkit_lean_result_granted(copy_ref(result));
  replica->state = quorumkit_lean_result_state(result);

  return (quorumkit_vote_result){
      .hard_state = {.term = quorumkit_lean_state_term(copy_ref(replica->state)),
                     .voted_for = quorumkit_lean_state_voted_for(copy_ref(replica->state)),
                     .has_vote = quorumkit_lean_state_has_vote(copy_ref(replica->state))},
      .granted = granted,
  };
}
