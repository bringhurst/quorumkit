#include <lean/lean.h>
#include <stdlib.h>

#include "quorumkit/paxos.h"
#include "quorumkit/runtime.h"

// Lean decides which promise wins. The host can keep large commands in
// its own store and use the winning peer number to retrieve the bytes.
uint8_t quorumkit_lean_paxos_valid(uint64_t size, uint64_t prepares, uint64_t accepts);
uint64_t quorumkit_lean_paxos_next_ballot(uint64_t size, uint64_t peer, uint64_t floor);
uint64_t quorumkit_lean_paxos_ballot_owner(uint64_t size, uint64_t ballot);
uint8_t quorumkit_lean_paxos_prepare(uint64_t promised, uint64_t ballot);
uint8_t quorumkit_lean_paxos_prepare_full(uint64_t size, uint64_t prepares, uint64_t accepts, uint64_t rows);
uint64_t quorumkit_lean_paxos_checkpoint_source(uint64_t here, lean_obj_arg cuts);
uint8_t quorumkit_lean_paxos_check_vote(uint64_t cut, uint64_t slot, uint64_t promised, uint64_t previous,
                                        uint64_t ballot, uint8_t same_entry);
lean_obj_res quorumkit_lean_paxos_promise(uint64_t peer, uint64_t ballot, uint64_t previous);
uint64_t quorumkit_lean_paxos_select(uint64_t size, uint64_t prepares, uint64_t accepts, uint64_t ballot,
                                     lean_obj_arg answers);
uint8_t quorumkit_lean_paxos_learned(uint64_t size, uint64_t prepares, uint64_t accepts, uint64_t mask);

bool quorumkit_paxos_valid(quorumkit_paxos_configuration group) {
  return group.size <= 64 && quorumkit_initialize() &&
         quorumkit_lean_paxos_valid(group.size, group.prepare_count, group.accept_count);
}

bool quorumkit_paxos_next_ballot(uint64_t size, uint64_t peer, uint64_t floor, uint64_t* next) {
  if (!next || peer >= size || size > 64 || !quorumkit_initialize()) {
    return false;
  }

  *next = quorumkit_lean_paxos_next_ballot(size, peer, floor);
  return true;
}

uint64_t quorumkit_paxos_ballot_owner(uint64_t size, uint64_t ballot) {
  if (size == 0 || size > 64 || ballot == 0 || !quorumkit_initialize()) {
    return UINT64_MAX;
  }

  return quorumkit_lean_paxos_ballot_owner(size, ballot);
}

bool quorumkit_paxos_prepare(uint64_t promised, uint64_t ballot) {
  return quorumkit_initialize() && quorumkit_lean_paxos_prepare(promised, ballot);
}

_Static_assert(QUORUMKIT_PAXOS_REFUSE == 0 && QUORUMKIT_PAXOS_REPLY == 1 && QUORUMKIT_PAXOS_SAVE == 2,
               "Match Paxos.Native.actionCode");

quorumkit_paxos_vote_action quorumkit_paxos_check_vote(uint64_t cut, uint64_t slot, uint64_t promised,
                                                       uint64_t previous, uint64_t ballot, bool same_entry) {
  if (!quorumkit_initialize()) {
    return QUORUMKIT_PAXOS_REFUSE;
  }

  return quorumkit_lean_paxos_check_vote(cut, slot, promised, previous, ballot, same_entry);
}

bool quorumkit_paxos_prepare_full(quorumkit_paxos_configuration group, uint64_t rows) {
  return group.size <= 64 && quorumkit_initialize() &&
         quorumkit_lean_paxos_prepare_full(group.size, group.prepare_count, group.accept_count, rows);
}

// Check the array length before copying. Pass every row to Promise.validBatch.
static lean_object* promises(uint64_t size, const quorumkit_paxos_promise* replies, size_t count) {
  if (!replies || count > size) {
    return NULL;
  }

  lean_object* answers = lean_alloc_array(count, count);
  for (size_t i = 0; i < count; ++i) {
    const quorumkit_paxos_promise reply = replies[i];
    lean_array_set_core(answers, i, quorumkit_lean_paxos_promise(reply.peer, reply.ballot, reply.accepted_ballot));
  }

  return answers;
}

static bool choose(uint64_t size, uint64_t selected, uint64_t* source) {
  if (selected > size) {
    return false;
  }

  *source = selected;
  return true;
}

static lean_obj_res words(const uint64_t* values, size_t count) {
  lean_object* array = lean_alloc_array(count, count);
  for (size_t i = 0; i < count; ++i) {
    lean_array_set_core(array, i, lean_box_uint64(values[i]));
  }
  return array;
}

bool quorumkit_paxos_checkpoint_source(uint64_t here, const uint64_t* cuts, size_t count, uint64_t* source) {
  if (!cuts || !source || count == 0 || count > 64 || !quorumkit_initialize()) {
    return false;
  }

  const uint64_t selected = quorumkit_lean_paxos_checkpoint_source(here, words(cuts, count));
  return choose(count, selected, source);
}

bool quorumkit_paxos_select(quorumkit_paxos_configuration group, uint64_t ballot,
                            const quorumkit_paxos_promise* replies, size_t count, uint64_t* source) {
  if (!quorumkit_paxos_valid(group) || !source) {
    return false;
  }

  lean_object* answers = promises(group.size, replies, count);
  if (!answers) {
    return false;
  }

  const uint64_t selected =
      quorumkit_lean_paxos_select(group.size, group.prepare_count, group.accept_count, ballot, answers);
  return choose(group.size, selected, source);
}

bool quorumkit_paxos_learned(quorumkit_paxos_configuration group, uint64_t accepted_by) {
  return quorumkit_paxos_valid(group) &&
         quorumkit_lean_paxos_learned(group.size, group.prepare_count, group.accept_count, accepted_by);
}

// Which combinations of answers can finish the drawing? Keep the checked
// policy alive across calls. A group can reuse it for every ballot and slot.
lean_obj_res quorumkit_lean_paxos_families(uint64_t size, lean_obj_arg prepares, lean_obj_arg accepts);
uint8_t quorumkit_lean_paxos_families_prepared(lean_obj_arg group, uint64_t mask);
uint8_t quorumkit_lean_paxos_families_learned(lean_obj_arg group, uint64_t mask);
uint64_t quorumkit_lean_paxos_families_select(lean_obj_arg group, uint64_t ballot, lean_obj_arg answers);

struct quorumkit_paxos_families {
  uint64_t size;
  lean_object* policy;
};

quorumkit_paxos_families* quorumkit_paxos_families_create(uint64_t size, const uint64_t* prepares, size_t prepare_count,
                                                          const uint64_t* accepts, size_t accept_count) {
  if (size == 0 || size > 64 || !prepares || !accepts || prepare_count > 64 || accept_count > 64 ||
      !quorumkit_initialize()) {
    return NULL;
  }

  lean_object* checked =
      quorumkit_lean_paxos_families(size, words(prepares, prepare_count), words(accepts, accept_count));
  if (lean_is_scalar(checked)) {
    return NULL;  // none
  }

  quorumkit_paxos_families* group = malloc(sizeof(*group));
  if (group) {
    group->size = size;
    group->policy = lean_ctor_get(checked, 0);
    lean_inc(group->policy);
  }
  lean_dec(checked);
  return group;
}

void quorumkit_paxos_families_destroy(quorumkit_paxos_families* group) {
  if (group) {
    lean_dec(group->policy);
    free(group);
  }
}

// Each exported Lean call consumes one reference.
static lean_obj_arg policy(const quorumkit_paxos_families* group) {
  lean_inc(group->policy);
  return group->policy;
}

bool quorumkit_paxos_families_prepared(const quorumkit_paxos_families* group, uint64_t promised_by) {
  return group && quorumkit_lean_paxos_families_prepared(policy(group), promised_by);
}

bool quorumkit_paxos_families_select(const quorumkit_paxos_families* group, uint64_t ballot,
                                     const quorumkit_paxos_promise* replies, size_t count, uint64_t* source) {
  if (!group || !source) {
    return false;
  }

  lean_object* answers = promises(group->size, replies, count);
  if (!answers) {
    return false;
  }

  const uint64_t selected = quorumkit_lean_paxos_families_select(policy(group), ballot, answers);
  return choose(group->size, selected, source);
}

bool quorumkit_paxos_families_learned(const quorumkit_paxos_families* group, uint64_t accepted_by) {
  return group && quorumkit_lean_paxos_families_learned(policy(group), accepted_by);
}
