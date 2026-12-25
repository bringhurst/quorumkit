#include <lean/lean.h>
#include <stdlib.h>
#include <string.h>

#include "quorumkit/abd/register.h"
#include "quorumkit/runtime.h"

// A one-door write finishes in the first call. Can the caller print the
// receipt yet? Hand out the image first. Keep the whole Lean step alive
// until the host confirms the save or closes the register.
lean_obj_res quorumkit_lean_abd_open(lean_obj_arg name, uint64_t peer, uint64_t size, uint64_t writer,
                                     lean_obj_arg initial, lean_obj_arg encoding, uint8_t create, uint64_t generation,
                                     lean_obj_arg image);
lean_obj_res quorumkit_lean_abd_begin(lean_obj_arg frame, uint8_t writing, lean_obj_arg value);
lean_obj_res quorumkit_lean_abd_receive(lean_obj_arg frame, uint64_t sender, lean_obj_arg packet);
lean_obj_res quorumkit_lean_abd_retry(lean_obj_arg frame);
uint8_t quorumkit_lean_abd_status(lean_obj_arg result);
lean_obj_res quorumkit_lean_abd_save(lean_obj_arg frame);
uint64_t quorumkit_lean_abd_generation(lean_obj_arg frame);
lean_obj_res quorumkit_lean_abd_fields(lean_obj_arg frame);
lean_obj_res quorumkit_lean_abd_packet(lean_obj_arg frame);
lean_obj_res quorumkit_lean_abd_value(lean_obj_arg frame);

_Static_assert(QUORUMKIT_ABD_OK == 0 && QUORUMKIT_ABD_EXHAUSTED == 3 && QUORUMKIT_ABD_CONFLICT == 4 &&
                   QUORUMKIT_ABD_BUSY == 5 && QUORUMKIT_ABD_NOT_WRITER == 6 && QUORUMKIT_ABD_LOST_RESERVATION == 7,
               "Match ABD.Native.status");

struct quorumkit_abd_register {
  lean_object* frame;
  lean_object* image;
  lean_object* value;
  lean_object* packet;
  bool staged;
  bool stopped;
};

static lean_obj_res share(lean_object* object) {
  lean_inc(object);
  return object;
}

static void discard(lean_object* object) {
  if (object) {
    lean_dec(object);
  }
}

void quorumkit_abd_close(quorumkit_abd_register* handle) {
  if (handle) {
    discard(handle->frame);
    discard(handle->image);
    discard(handle->value);
    discard(handle->packet);
    free(handle);
  }
}

static bool fits(quorumkit_abd_bytes input, size_t limit) {
  return input.size <= limit && (input.size == 0 || input.data);
}

static lean_obj_res copy(quorumkit_abd_bytes input) {
  lean_object* bytes = lean_alloc_sarray(1, input.size, input.size);
  if (input.size) {
    memcpy(lean_sarray_cptr(bytes), input.data, input.size);
  }

  return bytes;
}

static quorumkit_abd_bytes view(b_lean_obj_arg bytes) {
  return (quorumkit_abd_bytes){lean_sarray_cptr(bytes), lean_sarray_size(bytes)};
}

// Both Option.some at open and Except.ok on a later event own one frame.
static void stage(quorumkit_abd_register* handle, lean_obj_arg result, quorumkit_abd_image* save) {
  discard(handle->frame);
  discard(handle->image);
  handle->frame = share(lean_ctor_get(result, 0));
  lean_dec(result);

  handle->staged = true;
  handle->image = quorumkit_lean_abd_save(share(handle->frame));
  *save = (quorumkit_abd_image){quorumkit_lean_abd_generation(share(handle->frame)), view(handle->image)};
}

static quorumkit_abd_status open_peer(const quorumkit_abd_options* options, const quorumkit_abd_image* saved,
                                      quorumkit_abd_register** handle, quorumkit_abd_image* save) {
  if (!options || !handle || !save || options->size > 64 || !fits(options->name, 255) ||
      !fits(options->encoding, 255) || !fits(options->initial, QUORUMKIT_ABD_MAX_VALUE)) {
    return QUORUMKIT_ABD_INVALID;
  }
  if (saved && !fits(saved->bytes, QUORUMKIT_ABD_MAX_RECORD)) {
    return QUORUMKIT_ABD_BAD_IMAGE;
  }
  if (!quorumkit_initialize()) {
    return QUORUMKIT_ABD_UNAVAILABLE;
  }

  const quorumkit_abd_image input = saved ? *saved : (quorumkit_abd_image){0};
  lean_object* result = quorumkit_lean_abd_open(copy(options->name), options->peer, options->size, options->writer,
                                                copy(options->initial), copy(options->encoding), !saved,
                                                input.generation, copy(input.bytes));
  if (lean_is_scalar(result)) {
    return saved ? QUORUMKIT_ABD_BAD_IMAGE : QUORUMKIT_ABD_INVALID;
  }

  quorumkit_abd_register* peer = calloc(1, sizeof(*peer));
  if (!peer) {
    lean_dec(result);
    return QUORUMKIT_ABD_UNAVAILABLE;
  }

  stage(peer, result, save);
  *handle = peer;
  return QUORUMKIT_ABD_OK;
}

quorumkit_abd_status quorumkit_abd_create(const quorumkit_abd_options* options, quorumkit_abd_register** handle,
                                          quorumkit_abd_image* save) {
  return open_peer(options, NULL, handle, save);
}

quorumkit_abd_status quorumkit_abd_reopen(const quorumkit_abd_options* options, const quorumkit_abd_image* saved,
                                          quorumkit_abd_register** handle, quorumkit_abd_image* save) {
  if (!saved) {
    return QUORUMKIT_ABD_BAD_IMAGE;
  }

  return open_peer(options, saved, handle, save);
}

static quorumkit_abd_status ready(const quorumkit_abd_register* handle, const quorumkit_abd_image* save) {
  if (!handle || !save) {
    return QUORUMKIT_ABD_INVALID;
  }
  if (handle->stopped) {
    return QUORUMKIT_ABD_STOPPED;
  }

  return handle->staged ? QUORUMKIT_ABD_BUSY : QUORUMKIT_ABD_OK;
}

static quorumkit_abd_status accept(quorumkit_abd_register* handle, lean_obj_arg result, quorumkit_abd_image* save) {
  const quorumkit_abd_status status = (quorumkit_abd_status)quorumkit_lean_abd_status(share(result));
  if (status == QUORUMKIT_ABD_OK) {
    stage(handle, result, save);
  } else {
    lean_dec(result);
    handle->stopped = status != QUORUMKIT_ABD_BUSY && status != QUORUMKIT_ABD_NOT_WRITER;
  }

  return status;
}

static quorumkit_abd_status begin(quorumkit_abd_register* handle, bool writing, quorumkit_abd_bytes value,
                                  quorumkit_abd_image* save) {
  const quorumkit_abd_status status = ready(handle, save);
  if (status != QUORUMKIT_ABD_OK) {
    return status;
  }
  if (!fits(value, QUORUMKIT_ABD_MAX_VALUE)) {
    return QUORUMKIT_ABD_INVALID;
  }

  return accept(handle, quorumkit_lean_abd_begin(share(handle->frame), writing, copy(value)), save);
}

quorumkit_abd_status quorumkit_abd_begin_read(quorumkit_abd_register* handle, quorumkit_abd_image* save) {
  return begin(handle, false, (quorumkit_abd_bytes){0}, save);
}

quorumkit_abd_status quorumkit_abd_begin_write(quorumkit_abd_register* handle, quorumkit_abd_bytes value,
                                               quorumkit_abd_image* save) {
  return begin(handle, true, value, save);
}

quorumkit_abd_status quorumkit_abd_receive(quorumkit_abd_register* handle, quorumkit_abd_peer sender,
                                           quorumkit_abd_bytes packet, quorumkit_abd_image* save) {
  const quorumkit_abd_status status = ready(handle, save);
  if (status != QUORUMKIT_ABD_OK) {
    return status;
  }
  if (!fits(packet, QUORUMKIT_ABD_MAX_RECORD)) {
    return QUORUMKIT_ABD_INVALID;
  }

  return accept(handle, quorumkit_lean_abd_receive(share(handle->frame), sender, copy(packet)), save);
}

quorumkit_abd_status quorumkit_abd_retry(quorumkit_abd_register* handle, quorumkit_abd_image* save) {
  const quorumkit_abd_status status = ready(handle, save);
  if (status != QUORUMKIT_ABD_OK) {
    return status;
  }

  return accept(handle, quorumkit_lean_abd_retry(share(handle->frame)), save);
}

static uint64_t field(b_lean_obj_arg fields, size_t index) {
  return lean_unbox_uint64(lean_array_get_core(fields, index));
}

quorumkit_abd_status quorumkit_abd_release(quorumkit_abd_register* handle, quorumkit_abd_step* step) {
  if (!handle || !step || !handle->staged) {
    return QUORUMKIT_ABD_INVALID;
  }

  discard(handle->packet);
  discard(handle->value);
  handle->packet = quorumkit_lean_abd_packet(share(handle->frame));
  handle->value = quorumkit_lean_abd_value(share(handle->frame));

  lean_object* fields = quorumkit_lean_abd_fields(share(handle->frame));
  *step = (quorumkit_abd_step){.local = {field(fields, 0), field(fields, 1)},
                               .phase = (quorumkit_abd_phase)field(fields, 2),
                               .pending = field(fields, 3),
                               .started = field(fields, 4),
                               .result = (quorumkit_abd_result)field(fields, 5),
                               .completed = field(fields, 6),
                               .tag = {field(fields, 7), field(fields, 8)},
                               .value = view(handle->value),
                               .destinations = field(fields, 9),
                               .packet = view(handle->packet)};
  lean_dec(fields);
  handle->staged = false;
  return QUORUMKIT_ABD_OK;
}
