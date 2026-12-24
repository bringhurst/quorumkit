#include <lean/lean.h>

#include "quorumkit/paxos.h"
#include "quorumkit/runtime.h"

// Lean decides which promise wins. The host can keep large commands in
// its own store and use the winning peer number to retrieve the bytes.
uint8_t quorumkit_lean_paxos_valid(uint64_t size, uint64_t prepares, uint64_t accepts);
uint8_t quorumkit_lean_paxos_prepare(uint64_t promised, uint64_t ballot);
uint8_t quorumkit_lean_paxos_accept(uint64_t promised, uint64_t previous, uint64_t ballot, uint8_t same_value);
lean_obj_res quorumkit_lean_paxos_promise(uint64_t peer, uint64_t ballot, uint64_t previous);
uint64_t quorumkit_lean_paxos_select(uint64_t size, uint64_t prepares, uint64_t accepts, uint64_t ballot,
                                     lean_obj_arg answers);
uint8_t quorumkit_lean_paxos_learned(uint64_t size, uint64_t prepares, uint64_t accepts, uint64_t mask);

bool quorumkit_paxos_valid(quorumkit_paxos_configuration group) {
  return group.size <= 64 && quorumkit_initialize() &&
         quorumkit_lean_paxos_valid(group.size, group.prepare_count, group.accept_count);
}

bool quorumkit_paxos_prepare(uint64_t promised, uint64_t ballot) {
  return quorumkit_initialize() && quorumkit_lean_paxos_prepare(promised, ballot);
}

bool quorumkit_paxos_accept(uint64_t promised, uint64_t previous, uint64_t ballot, bool same_value) {
  return previous <= promised && quorumkit_initialize() &&
         quorumkit_lean_paxos_accept(promised, previous, ballot, same_value);
}

bool quorumkit_paxos_select(quorumkit_paxos_configuration group, uint64_t ballot,
                            const quorumkit_paxos_promise* replies, size_t count, uint64_t* source) {
  if (!quorumkit_paxos_valid(group) || !source || !replies || count > group.size) {
    return false;
  }

  // Each reported command must have an unambiguous source. A promise
  // reports votes stored before the peer advanced to this ballot.
  uint64_t seen = 0;
  for (size_t i = 0; i < count; ++i) {
    const quorumkit_paxos_promise reply = replies[i];
    if (reply.peer >= group.size || reply.accepted_ballot >= ballot) {
      return false;
    }

    const uint64_t bit = UINT64_C(1) << reply.peer;
    if (seen & bit) {
      return false;
    }
    seen |= bit;
  }

  lean_object* answers = lean_alloc_array(count, count);
  for (size_t i = 0; i < count; ++i) {
    const quorumkit_paxos_promise reply = replies[i];
    lean_array_set_core(answers, i, quorumkit_lean_paxos_promise(reply.peer, reply.ballot, reply.accepted_ballot));
  }

  const uint64_t selected =
      quorumkit_lean_paxos_select(group.size, group.prepare_count, group.accept_count, ballot, answers);
  if (selected > group.size) {
    return false;
  }

  *source = selected;
  return true;
}

bool quorumkit_paxos_learned(quorumkit_paxos_configuration group, uint64_t accepted_by) {
  return quorumkit_paxos_valid(group) &&
         quorumkit_lean_paxos_learned(group.size, group.prepare_count, group.accept_count, accepted_by);
}
