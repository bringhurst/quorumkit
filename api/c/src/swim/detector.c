#include <lean/lean.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#include "quorumkit/runtime.h"
#include "quorumkit/swim.h"

// A passes back a timer from the last step. When can we free it?
// Copy the inputs first. Keep the previous frame until Lean accepts
// the event and checks every output, including the new deadlines.
lean_obj_res quorumkit_lean_swim_report(uint64_t subject, uint64_t incarnation, uint64_t state);
lean_obj_res quorumkit_lean_swim_open(uint64_t node, uint64_t boot, uint64_t now, uint64_t wait, uint64_t period,
                                      uint64_t grace, uint64_t copies, uint64_t room, lean_obj_arg others);
lean_obj_res quorumkit_lean_swim_probe(lean_obj_arg frame, uint64_t now, uint64_t subject, lean_obj_arg helpers);
lean_obj_res quorumkit_lean_swim_receive(lean_obj_arg frame, uint64_t now, uint64_t sender, lean_obj_arg bytes);
lean_obj_res quorumkit_lean_swim_timeout(lean_obj_arg frame, uint64_t now, lean_obj_arg timer);
lean_obj_res quorumkit_lean_swim_notice(lean_obj_arg frame, uint64_t now, uint64_t subject, uint64_t incarnation,
                                        uint64_t state);
uint8_t quorumkit_lean_swim_status(lean_obj_arg result);
uint64_t quorumkit_lean_swim_incarnation(lean_obj_arg frame);
lean_obj_res quorumkit_lean_swim_packets(lean_obj_arg frame);
lean_obj_res quorumkit_lean_swim_timers(lean_obj_arg frame);
lean_obj_res quorumkit_lean_swim_changes(lean_obj_arg frame);
lean_obj_res quorumkit_lean_swim_result(lean_obj_arg frame);

_Static_assert(QUORUMKIT_SWIM_OK == 0 && QUORUMKIT_SWIM_INVALID == 1 && QUORUMKIT_SWIM_EXHAUSTED == 2,
               "Match SWIM.Native.status");
_Static_assert(QUORUMKIT_SWIM_ALIVE == 0 && QUORUMKIT_SWIM_SUSPECT == 1 && QUORUMKIT_SWIM_DEAD == 2 &&
                   QUORUMKIT_SWIM_LEFT == 3,
               "Match SWIM.Health.rank");
_Static_assert(QUORUMKIT_SWIM_ASK == 0 && QUORUMKIT_SWIM_DEADLINE == 1 && QUORUMKIT_SWIM_EXPIRE == 2,
               "Match SWIM.Native.readTimer");
_Static_assert(QUORUMKIT_SWIM_MISSED == 0 && QUORUMKIT_SWIM_DIRECT == 1 && QUORUMKIT_SWIM_RELAYED == 2,
               "Match SWIM.Native.outcome");

struct quorumkit_swim {
  pthread_t owner;
  lean_object* frame;
  quorumkit_swim_packet packets[QUORUMKIT_SWIM_MAX_HELPERS];
  quorumkit_swim_timer timers[QUORUMKIT_SWIM_MAX_PEERS + 1];
  quorumkit_swim_view changes[QUORUMKIT_SWIM_MAX_PEERS];
  quorumkit_swim_result result;
};

static bool owns(const quorumkit_swim* handle) { return handle && pthread_equal(handle->owner, pthread_self()); }

static lean_obj_res share(lean_object* value) {
  lean_inc(value);
  return value;
}

static lean_obj_res words(const uint64_t* values, size_t count) {
  lean_object* array = lean_alloc_array(count, count);
  for (size_t i = 0; i < count; ++i) {
    lean_array_set_core(array, i, lean_box_uint64(values[i]));
  }

  return array;
}

static uint64_t field(b_lean_obj_arg row, size_t index) { return lean_unbox_uint64(lean_array_get_core(row, index)); }

static quorumkit_swim_timer timer_row(b_lean_obj_arg row) {
  return (quorumkit_swim_timer){field(row, 0), field(row, 1), field(row, 2), field(row, 3),
                                field(row, 4), field(row, 5), field(row, 6)};
}

static quorumkit_swim_view view_row(b_lean_obj_arg row) {
  return (quorumkit_swim_view){field(row, 0), {field(row, 1), field(row, 2), field(row, 3)}, field(row, 4)};
}

static quorumkit_swim_result probe_result(b_lean_obj_arg row) {
  return (quorumkit_swim_result){field(row, 0), field(row, 1), field(row, 2), field(row, 3), field(row, 4),
                                 field(row, 5), field(row, 6), field(row, 7), field(row, 8), field(row, 9)};
}

// Frame.send owns each packet's bytes. Drop the temporary references
// after copying the routes and local observations.
static quorumkit_swim_status publish(quorumkit_swim* handle, b_lean_obj_arg frame, quorumkit_swim_step* step) {
  lean_object* packets = quorumkit_lean_swim_packets(share(frame));
  lean_object* timers = quorumkit_lean_swim_timers(share(frame));
  lean_object* changes = quorumkit_lean_swim_changes(share(frame));
  lean_object* result = quorumkit_lean_swim_result(share(frame));

  if (lean_array_size(packets) > QUORUMKIT_SWIM_MAX_HELPERS || lean_array_size(timers) > QUORUMKIT_SWIM_MAX_PEERS + 1 ||
      lean_array_size(changes) > QUORUMKIT_SWIM_MAX_PEERS) {
    lean_dec(packets);
    lean_dec(timers);
    lean_dec(changes);
    lean_dec(result);
    return QUORUMKIT_SWIM_UNAVAILABLE;
  }

  if (handle->frame) {
    lean_dec(handle->frame);
  }

  handle->frame = share(frame);

  *step = (quorumkit_swim_step){.incarnation = quorumkit_lean_swim_incarnation(share(handle->frame)),
                                .packets = handle->packets,
                                .packet_count = lean_array_size(packets),
                                .timers = handle->timers,
                                .timer_count = lean_array_size(timers),
                                .changes = handle->changes,
                                .change_count = lean_array_size(changes)};

  for (size_t i = 0; i < step->packet_count; ++i) {
    lean_object* pair = lean_array_get_core(packets, i);
    uint64_t to = lean_unbox_uint64(lean_ctor_get(pair, 0));
    lean_object* bytes = lean_ctor_get(pair, 1);
    handle->packets[i] = (quorumkit_swim_packet){to, lean_sarray_cptr(bytes), lean_sarray_size(bytes)};
  }

  for (size_t i = 0; i < step->timer_count; ++i) {
    handle->timers[i] = timer_row(lean_array_get_core(timers, i));
  }

  for (size_t i = 0; i < step->change_count; ++i) {
    handle->changes[i] = view_row(lean_array_get_core(changes, i));
  }

  if (lean_array_size(result)) {
    handle->result = probe_result(result);
    step->result = &handle->result;
  }

  lean_dec(packets);
  lean_dec(timers);
  lean_dec(changes);
  lean_dec(result);
  return QUORUMKIT_SWIM_OK;
}

static quorumkit_swim_status accept(quorumkit_swim* handle, lean_obj_arg result, quorumkit_swim_step* step) {
  quorumkit_swim_status status = quorumkit_lean_swim_status(share(result));
  if (status == QUORUMKIT_SWIM_OK) {
    status = publish(handle, lean_ctor_get(result, 0), step);
  }

  lean_dec(result);
  return status;
}

quorumkit_swim_status quorumkit_swim_open(const quorumkit_swim_options* options, uint64_t now,
                                          const quorumkit_swim_report* others, size_t count, quorumkit_swim** handle,
                                          quorumkit_swim_step* step) {
  if (!options || !handle || !step || count > QUORUMKIT_SWIM_MAX_PEERS || (count && !others)) {
    return QUORUMKIT_SWIM_INVALID;
  }

  if (!quorumkit_initialize()) {
    return QUORUMKIT_SWIM_UNAVAILABLE;
  }

  quorumkit_swim* peer = calloc(1, sizeof(*peer));
  if (!peer) {
    return QUORUMKIT_SWIM_UNAVAILABLE;
  }

  peer->owner = pthread_self();

  lean_object* rows = lean_alloc_array(count, count);
  for (size_t i = 0; i < count; ++i) {
    const quorumkit_swim_report r = others[i];
    lean_array_set_core(rows, i, quorumkit_lean_swim_report(r.subject, r.incarnation, r.state));
  }

  lean_object* result = quorumkit_lean_swim_open(options->node, options->boot, now, options->wait, options->period,
                                                 options->grace, options->copies, options->room, rows);
  const quorumkit_swim_status status = accept(peer, result, step);
  if (status == QUORUMKIT_SWIM_OK) {
    *handle = peer;
  } else {
    free(peer);
  }

  return status;
}

quorumkit_swim_status quorumkit_swim_probe(quorumkit_swim* handle, uint64_t now, uint64_t subject,
                                           const uint64_t* helpers, size_t count, quorumkit_swim_step* step) {
  if (!owns(handle) || !step || count > QUORUMKIT_SWIM_MAX_HELPERS || (count && !helpers)) {
    return QUORUMKIT_SWIM_INVALID;
  }

  return accept(handle, quorumkit_lean_swim_probe(share(handle->frame), now, subject, words(helpers, count)), step);
}

quorumkit_swim_status quorumkit_swim_receive(quorumkit_swim* handle, uint64_t now, uint64_t sender, const uint8_t* data,
                                             size_t size, quorumkit_swim_step* step) {
  if (!owns(handle) || !step || !data || !size || size > QUORUMKIT_SWIM_MAX_PACKET) {
    return QUORUMKIT_SWIM_INVALID;
  }

  lean_object* bytes = lean_alloc_sarray(1, size, size);
  memcpy(lean_sarray_cptr(bytes), data, size);

  return accept(handle, quorumkit_lean_swim_receive(share(handle->frame), now, sender, bytes), step);
}

quorumkit_swim_status quorumkit_swim_timeout(quorumkit_swim* handle, uint64_t now, const quorumkit_swim_timer* timer,
                                             quorumkit_swim_step* step) {
  if (!owns(handle) || !step || !timer) {
    return QUORUMKIT_SWIM_INVALID;
  }

  const uint64_t token[] = {timer->kind,     timer->observer,    timer->subject, timer->boot,
                            timer->sequence, timer->incarnation, timer->due};
  return accept(handle, quorumkit_lean_swim_timeout(share(handle->frame), now, words(token, 7)), step);
}

quorumkit_swim_status quorumkit_swim_notice(quorumkit_swim* handle, uint64_t now, const quorumkit_swim_report* report,
                                            quorumkit_swim_step* step) {
  if (!owns(handle) || !step || !report) {
    return QUORUMKIT_SWIM_INVALID;
  }

  lean_object* result =
      quorumkit_lean_swim_notice(share(handle->frame), now, report->subject, report->incarnation, report->state);
  return accept(handle, result, step);
}

quorumkit_swim_status quorumkit_swim_close(quorumkit_swim* handle) {
  if (!owns(handle)) {
    return QUORUMKIT_SWIM_INVALID;
  }

  lean_dec(handle->frame);
  free(handle);
  return QUORUMKIT_SWIM_OK;
}
