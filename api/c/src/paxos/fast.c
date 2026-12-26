#include "quorumkit/paxos/fast.h"

#include <lean/lean.h>
#include <string.h>

#include "quorumkit/runtime.h"

// Which two voters reported the same name? Send the bytes to Lean so
// it can compare commands even when they live in different buffers.
lean_obj_res quorumkit_lean_fast_group(uint64_t size, uint64_t prepares, uint64_t classic, uint64_t fast);
uint8_t quorumkit_lean_fast_valid(lean_obj_arg group);
uint8_t quorumkit_lean_fast_is_fast(uint64_t round);
uint64_t quorumkit_lean_fast_next_round(uint64_t size, uint64_t peer, uint64_t floor, uint8_t fast);
uint8_t quorumkit_lean_fast_prepare(lean_obj_arg group, uint64_t peer, uint64_t sender, uint64_t promised,
                                    uint64_t round);
lean_obj_res quorumkit_lean_fast_vote(uint64_t round, lean_obj_arg command);
lean_obj_res quorumkit_lean_fast_promise(uint64_t peer, uint64_t round, lean_obj_arg previous);
uint64_t quorumkit_lean_fast_invite(lean_obj_arg group, uint64_t owner, uint64_t round, lean_obj_arg answers,
                                    lean_obj_arg fresh);
uint8_t quorumkit_lean_fast_cast(lean_obj_arg group, uint64_t peer, uint64_t sender, uint64_t promised,
                                 lean_obj_arg previous, lean_obj_arg fixed, uint64_t round, lean_obj_arg command);
uint8_t quorumkit_lean_fast_learned(lean_obj_arg group, uint64_t round, uint64_t mask);

static bool fits(quorumkit_paxos_fast_configuration group) {
  return group.size > 0 && group.size <= 64 && quorumkit_initialize();
}

static lean_obj_res rules(quorumkit_paxos_fast_configuration group) {
  return quorumkit_lean_fast_group(group.size, group.prepare_count, group.classic_count, group.fast_count);
}

bool quorumkit_paxos_fast_valid(quorumkit_paxos_fast_configuration group) {
  return fits(group) && quorumkit_lean_fast_valid(rules(group));
}

quorumkit_paxos_round_kind quorumkit_paxos_fast_kind(uint64_t round) {
  if (round == 0 || !quorumkit_initialize()) {
    return QUORUMKIT_PAXOS_NO_ROUND;
  }

  return quorumkit_lean_fast_is_fast(round) ? QUORUMKIT_PAXOS_FAST_ROUND : QUORUMKIT_PAXOS_CLASSIC_ROUND;
}

bool quorumkit_paxos_fast_next_round(uint64_t size, uint64_t peer, uint64_t floor, quorumkit_paxos_round_kind requested,
                                     uint64_t* next) {
  if (!next || peer >= size || size > 64 ||
      (requested != QUORUMKIT_PAXOS_FAST_ROUND && requested != QUORUMKIT_PAXOS_CLASSIC_ROUND) ||
      !quorumkit_initialize()) {
    return false;
  }

  *next = quorumkit_lean_fast_next_round(size, peer, floor, requested == QUORUMKIT_PAXOS_FAST_ROUND);
  return true;
}

bool quorumkit_paxos_fast_prepare(quorumkit_paxos_fast_configuration group, uint64_t peer, uint64_t sender,
                                  uint64_t promised, uint64_t round) {
  return fits(group) && quorumkit_lean_fast_prepare(rules(group), peer, sender, promised, round);
}

static bool valid_command(quorumkit_paxos_fast_command command) {
  return command.size <= QUORUMKIT_PAXOS_FAST_MAX_BYTES && (command.size == 0 || command.bytes);
}

static bool valid_vote(quorumkit_paxos_fast_vote vote) {
  return valid_command(vote.command) && (vote.round != 0 || vote.command.size == 0);
}

static lean_obj_res copy_bytes(quorumkit_paxos_fast_command command) {
  lean_object* bytes = lean_alloc_sarray(1, command.size, command.size);
  if (command.size != 0) {
    memcpy(lean_sarray_cptr(bytes), command.bytes, command.size);
  }
  return bytes;
}

static lean_obj_res optional(const quorumkit_paxos_fast_command* command) {
  if (!command) {
    return lean_box(0);
  }

  lean_object* some = lean_alloc_ctor(1, 1, 0);
  lean_ctor_set(some, 0, copy_bytes(*command));
  return some;
}

static lean_obj_res previous_vote(quorumkit_paxos_fast_vote vote) {
  return quorumkit_lean_fast_vote(vote.round, copy_bytes(vote.command));
}

bool quorumkit_paxos_fast_invite(quorumkit_paxos_fast_configuration group, uint64_t coordinator, uint64_t round,
                                 const quorumkit_paxos_fast_promise* replies, size_t count,
                                 const quorumkit_paxos_fast_command* fresh,
                                 const quorumkit_paxos_fast_command** fixed) {
  if (!fits(group) || !replies || count > group.size || (fresh && !valid_command(*fresh)) || !fixed) {
    return false;
  }

  for (size_t i = 0; i < count; ++i) {
    if (!valid_vote(replies[i].previous)) {
      return false;
    }
  }

  lean_object* answers = lean_alloc_array(count, count);
  for (size_t i = 0; i < count; ++i) {
    const quorumkit_paxos_fast_promise reply = replies[i];
    lean_object* row = quorumkit_lean_fast_promise(reply.peer, reply.round, previous_vote(reply.previous));
    lean_array_set_core(answers, i, row);
  }

  // See History.Fast.invite_command. An empty command still has a row.
  const uint64_t row = quorumkit_lean_fast_invite(rules(group), coordinator, round, answers, optional(fresh));
  if (row < count) {
    *fixed = &replies[row].previous.command;
  } else if (row == 64 && fresh) {
    *fixed = fresh;
  } else if (row == 65) {
    *fixed = NULL;
  } else {
    return false;
  }

  return true;
}

bool quorumkit_paxos_fast_cast(quorumkit_paxos_fast_configuration group, uint64_t peer, uint64_t sender,
                               uint64_t promised, quorumkit_paxos_fast_vote previous,
                               const quorumkit_paxos_fast_command* fixed, quorumkit_paxos_fast_vote incoming) {
  if (!fits(group) || previous.round > promised || !valid_vote(previous) || (fixed && !valid_command(*fixed)) ||
      !valid_command(incoming.command)) {
    return false;
  }

  return quorumkit_lean_fast_cast(rules(group), peer, sender, promised, previous_vote(previous), optional(fixed),
                                  incoming.round, copy_bytes(incoming.command));
}

bool quorumkit_paxos_fast_learned(quorumkit_paxos_fast_configuration group, uint64_t round, uint64_t accepted_by) {
  return fits(group) && quorumkit_lean_fast_learned(rules(group), round, accepted_by);
}
