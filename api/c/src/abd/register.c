#include <lean/lean.h>

#include "quorumkit/abd.h"
#include "quorumkit/runtime.h"

// What crosses the runtime boundary? Lean sees tags and peer numbers.
// The host can copy even a large value straight from the winning report.
uint8_t quorumkit_lean_abd_valid(uint64_t size, uint64_t queries, uint64_t copies);
uint64_t quorumkit_lean_abd_successor(uint64_t counter, uint64_t reserved);
uint8_t quorumkit_lean_abd_install(uint64_t stored, uint64_t owner, uint64_t counter, uint64_t writer, uint8_t same);
lean_obj_res quorumkit_lean_abd_report(uint64_t peer, uint64_t owner, uint64_t sequence, uint64_t counter,
                                       uint64_t writer);
uint64_t quorumkit_lean_abd_select(uint64_t size, uint64_t queries, uint64_t copies, uint64_t owner, uint64_t sequence,
                                   lean_obj_arg reports);
lean_obj_res quorumkit_lean_abd_ack(uint64_t peer, uint64_t owner, uint64_t sequence, uint64_t counter, uint64_t writer,
                                    uint64_t floor, uint64_t source);
uint8_t quorumkit_lean_abd_acknowledged(uint64_t size, uint64_t queries, uint64_t copies, uint64_t owner,
                                        uint64_t sequence, uint64_t counter, uint64_t writer, lean_obj_arg acks);

_Static_assert(QUORUMKIT_ABD_OK == 0 && QUORUMKIT_ABD_INVALID == 1 && QUORUMKIT_ABD_INCOMPLETE == 2,
               "Match ABD.Native.acknowledged");

bool quorumkit_abd_valid(quorumkit_abd_configuration group) {
  return group.size <= 64 && quorumkit_initialize() &&
         quorumkit_lean_abd_valid(group.size, group.query_count, group.propagation_count);
}

static bool valid_tag(quorumkit_abd_configuration group, quorumkit_abd_tag tag) {
  return tag.writer < group.size && tag.counter <= INT64_MAX && (tag.counter != 0 || tag.writer == 0);
}

static bool valid_request(quorumkit_abd_configuration group, quorumkit_abd_request request) {
  return request.owner < group.size && request.sequence > 0 && request.sequence <= INT64_MAX;
}

quorumkit_abd_status quorumkit_abd_successor(quorumkit_abd_configuration group, quorumkit_abd_peer writer,
                                             uint64_t reserved, quorumkit_abd_tag observed, quorumkit_abd_tag* next) {
  if (!next || !quorumkit_abd_valid(group) || writer >= group.size || reserved > INT64_MAX ||
      !valid_tag(group, observed)) {
    return QUORUMKIT_ABD_INVALID;
  }

  const uint64_t counter = quorumkit_lean_abd_successor(observed.counter, reserved);
  if (!counter) {
    return QUORUMKIT_ABD_EXHAUSTED;
  }

  *next = (quorumkit_abd_tag){counter, writer};
  return QUORUMKIT_ABD_OK;
}

quorumkit_abd_status quorumkit_abd_install(quorumkit_abd_configuration group, quorumkit_abd_tag stored,
                                           quorumkit_abd_tag incoming, bool same_value, bool* replace) {
  if (!replace || !quorumkit_abd_valid(group) || !valid_tag(group, stored) || !valid_tag(group, incoming)) {
    return QUORUMKIT_ABD_INVALID;
  }

  const uint8_t action =
      quorumkit_lean_abd_install(stored.counter, stored.writer, incoming.counter, incoming.writer, same_value);
  if (action == 2) {
    return QUORUMKIT_ABD_CONFLICT;
  }

  *replace = action == 1;
  return QUORUMKIT_ABD_OK;
}

quorumkit_abd_status quorumkit_abd_select(quorumkit_abd_configuration group, quorumkit_abd_request request,
                                          const quorumkit_abd_report* reports, size_t count,
                                          quorumkit_abd_peer* source) {
  if (!source || (!reports && count) || !quorumkit_abd_valid(group) || !valid_request(group, request) ||
      count > group.size) {
    return QUORUMKIT_ABD_INVALID;
  }

  for (size_t i = 0; i < count; ++i) {
    if (!valid_tag(group, reports[i].tag)) {
      return QUORUMKIT_ABD_INVALID;
    }
  }

  lean_object* answers = lean_alloc_array(count, count);
  for (size_t i = 0; i < count; ++i) {
    const quorumkit_abd_report report = reports[i];
    lean_array_set_core(answers, i,
                        quorumkit_lean_abd_report(report.peer, report.request.owner, report.request.sequence,
                                                  report.tag.counter, report.tag.writer));
  }

  const uint64_t peer = quorumkit_lean_abd_select(group.size, group.query_count, group.propagation_count, request.owner,
                                                  request.sequence, answers);
  if (peer >= group.size) {
    return peer == group.size ? QUORUMKIT_ABD_INCOMPLETE : QUORUMKIT_ABD_INVALID;
  }

  *source = peer;
  return QUORUMKIT_ABD_OK;
}

quorumkit_abd_status quorumkit_abd_acknowledged(quorumkit_abd_configuration group, quorumkit_abd_request request,
                                                quorumkit_abd_tag requested, const quorumkit_abd_ack* replies,
                                                size_t count) {
  if ((!replies && count) || !quorumkit_abd_valid(group) || !valid_request(group, request) ||
      !valid_tag(group, requested) || count > group.size) {
    return QUORUMKIT_ABD_INVALID;
  }

  for (size_t i = 0; i < count; ++i) {
    if (!valid_tag(group, replies[i].saved)) {
      return QUORUMKIT_ABD_INVALID;
    }
  }

  lean_object* answers = lean_alloc_array(count, count);
  for (size_t i = 0; i < count; ++i) {
    const quorumkit_abd_ack ack = replies[i];
    lean_array_set_core(answers, i,
                        quorumkit_lean_abd_ack(ack.peer, ack.request.owner, ack.request.sequence, ack.requested.counter,
                                               ack.requested.writer, ack.saved.counter, ack.saved.writer));
  }

  return (quorumkit_abd_status)quorumkit_lean_abd_acknowledged(group.size, group.query_count, group.propagation_count,
                                                               request.owner, request.sequence, requested.counter,
                                                               requested.writer, answers);
}
