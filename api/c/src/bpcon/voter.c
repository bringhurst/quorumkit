#include <string.h>

#include "evidence.h"
#include "quorumkit/runtime.h"

// D approved Shirley. Can it still vote for Steve? Pass the signed
// approvals to the same rules as History.vote_save. The result pairs
// a replacement image with the bytes D can sign after publication.
lean_obj_res quorumkit_lean_bpcon_drawing(lean_obj_arg group, uint64_t configuration, lean_obj_arg keys, uint64_t slot);
lean_obj_res quorumkit_lean_bpcon_create(lean_obj_arg drawing, uint8_t peer);
lean_obj_res quorumkit_lean_bpcon_open(lean_obj_arg drawing, uint8_t peer, lean_obj_arg image);
lean_obj_res quorumkit_lean_bpcon_status(lean_obj_arg image);
lean_obj_res quorumkit_lean_bpcon_prepare(lean_obj_arg image, uint64_t round);
lean_obj_res quorumkit_lean_bpcon_page(uint8_t peer, lean_obj_arg payload);
lean_obj_res quorumkit_lean_bpcon_approve(lean_obj_arg image, uint64_t round, lean_obj_arg name, uint64_t prior,
                                          lean_obj_arg pages);
lean_obj_res quorumkit_lean_bpcon_body(lean_obj_arg image, uint64_t round, lean_obj_arg name);
lean_obj_res quorumkit_lean_bpcon_cast(lean_obj_arg image, uint64_t round, lean_obj_arg name, lean_obj_arg payload,
                                       lean_obj_arg signers);

static quorumkit_bpcon_action drawing(const quorumkit_bpcon_drawing* d, uint8_t peer, lean_object** result) {
  Fingerprints roster;
  const quorumkit_bpcon_result enrolled = bpcon_enroll(d, &roster);
  if (enrolled == QUORUMKIT_BPCON_UNAVAILABLE) {
    return QUORUMKIT_BPCON_VOTER_UNAVAILABLE;
  }
  if (enrolled != QUORUMKIT_BPCON_VERIFIED || peer >= d->voter_count) {
    return QUORUMKIT_BPCON_INVALID_INPUT;
  }

  if (!quorumkit_initialize()) {
    return QUORUMKIT_BPCON_VOTER_UNAVAILABLE;
  }

  *result = quorumkit_lean_bpcon_drawing(bpcon_bytes(d->group, d->group_size), d->configuration,
                                         bpcon_bytes(roster.bytes, d->voter_count * kFingerprint), d->slot);
  return QUORUMKIT_BPCON_READY;
}

static bool copy_image(b_lean_obj_arg bytes, quorumkit_bpcon_image* image) {
  const size_t size = lean_sarray_size(bytes);
  if (!size || size > sizeof(image->bytes)) {
    return false;
  }

  image->size = size;
  memcpy(image->bytes, lean_sarray_cptr(bytes), size);
  return true;
}

quorumkit_bpcon_action quorumkit_bpcon_v2_create(const quorumkit_bpcon_drawing* d, uint8_t peer,
                                                 quorumkit_bpcon_image* image) {
  if (!image) {
    return QUORUMKIT_BPCON_INVALID_INPUT;
  }

  lean_object* shop;
  const quorumkit_bpcon_action action = drawing(d, peer, &shop);
  if (action != QUORUMKIT_BPCON_READY) {
    return action;
  }

  lean_object* bytes = quorumkit_lean_bpcon_create(shop, peer);
  const bool ok = copy_image(bytes, image);
  lean_dec(bytes);
  return ok ? QUORUMKIT_BPCON_READY : QUORUMKIT_BPCON_VOTER_UNAVAILABLE;
}

static quorumkit_bpcon_action reopen(quorumkit_bpcon_voter voter, lean_object** image) {
  if (!voter.saved || !voter.saved->size || voter.saved->size > sizeof(voter.saved->bytes)) {
    return QUORUMKIT_BPCON_INVALID_IMAGE;
  }

  lean_object* shop;
  const quorumkit_bpcon_action action = drawing(voter.drawing, voter.peer, &shop);
  if (action != QUORUMKIT_BPCON_READY) {
    return action;
  }

  lean_object* read = quorumkit_lean_bpcon_open(shop, voter.peer, bpcon_bytes(voter.saved->bytes, voter.saved->size));
  if (lean_is_scalar(read)) {
    return QUORUMKIT_BPCON_INVALID_IMAGE;
  }

  *image = lean_ctor_get(read, 0);
  lean_inc(*image);
  lean_dec(read);
  return QUORUMKIT_BPCON_READY;
}

quorumkit_bpcon_action quorumkit_bpcon_v2_reopen(quorumkit_bpcon_voter voter, quorumkit_bpcon_status* status) {
  if (!status) {
    return QUORUMKIT_BPCON_INVALID_INPUT;
  }

  lean_object* image;
  const quorumkit_bpcon_action action = reopen(voter, &image);
  if (action != QUORUMKIT_BPCON_READY) {
    return action;
  }

  lean_object* fields = quorumkit_lean_bpcon_status(image);
  status->floor = lean_unbox_uint64(lean_array_get_core(fields, 0));
  status->last_approval = lean_unbox_uint64(lean_array_get_core(fields, 1));
  status->last_vote = lean_unbox_uint64(lean_array_get_core(fields, 2));
  status->approval_count = (size_t)lean_unbox_uint64(lean_array_get_core(fields, 3));
  lean_dec(fields);
  return QUORUMKIT_BPCON_READY;
}

// Copy only a complete pair. The caller can release the previous image
// once it has published this one and ruled out rollback.
static quorumkit_bpcon_action stage(lean_obj_arg result, quorumkit_bpcon_save* save) {
  quorumkit_bpcon_action action = QUORUMKIT_BPCON_REFUSED;
  if (lean_array_size(result) == 2) {
    lean_object* image = lean_array_get_core(result, 0);
    lean_object* text = lean_array_get_core(result, 1);
    const size_t size = lean_sarray_size(text);
    if (size && size <= sizeof(save->text) && copy_image(image, &save->image)) {
      save->size = size;
      memcpy(save->text, lean_sarray_cptr(text), size);
      action = QUORUMKIT_BPCON_READY;
    } else {
      action = QUORUMKIT_BPCON_VOTER_UNAVAILABLE;
    }
  }

  lean_dec(result);
  return action;
}

quorumkit_bpcon_action quorumkit_bpcon_v2_prepare(quorumkit_bpcon_voter voter, uint64_t round,
                                                  quorumkit_bpcon_save* save) {
  if (!save || !round) {
    return QUORUMKIT_BPCON_INVALID_INPUT;
  }

  lean_object* image;
  const quorumkit_bpcon_action action = reopen(voter, &image);
  if (action != QUORUMKIT_BPCON_READY) {
    return action;
  }
  return stage(quorumkit_lean_bpcon_prepare(image, round), save);
}

static bool valid(quorumkit_bpcon_proposal proposal) {
  return proposal.round && proposal.size <= QUORUMKIT_BPCON_MAX_VALUE && (!proposal.size || proposal.value);
}

static quorumkit_bpcon_action authenticate(const quorumkit_bpcon_drawing* d, uint8_t peer, const uint8_t* message,
                                           size_t size, const uint8_t* signature) {
  const quorumkit_bpcon_result checked = bpcon_signature(&d->voters[peer], message, size, signature);
  if (checked == QUORUMKIT_BPCON_VERIFIED) {
    return QUORUMKIT_BPCON_READY;
  }
  return checked == QUORUMKIT_BPCON_UNAVAILABLE ? QUORUMKIT_BPCON_VOTER_UNAVAILABLE : QUORUMKIT_BPCON_INVALID_EVIDENCE;
}

// Every page must come from a different voter. The approval witnesses
// in BP3c need not belong to the quorum that passes the vote check.
static quorumkit_bpcon_action pages(const quorumkit_bpcon_drawing* d, const quorumkit_bpcon_report* reports,
                                    size_t count) {
  if (!reports || count > d->voter_count || count < 2 * (d->voter_count / 3) + 1) {
    return QUORUMKIT_BPCON_INVALID_EVIDENCE;
  }

  uint64_t seen = 0;
  for (size_t i = 0; i < count; ++i) {
    const quorumkit_bpcon_report* report = &reports[i];
    if (!report->text || !report->size || report->size > QUORUMKIT_BPCON_MAX_TEXT) {
      return QUORUMKIT_BPCON_INVALID_EVIDENCE;
    }

    const uint8_t peer = report->text[report->size - 1];
    if (peer >= d->voter_count || (seen & (UINT64_C(1) << peer))) {
      return QUORUMKIT_BPCON_INVALID_EVIDENCE;
    }
    seen |= UINT64_C(1) << peer;

    const quorumkit_bpcon_action action = authenticate(d, peer, report->text, report->size, report->signature);
    if (action != QUORUMKIT_BPCON_READY) {
      return action;
    }
  }
  return QUORUMKIT_BPCON_READY;
}

quorumkit_bpcon_action quorumkit_bpcon_v2_approve(quorumkit_bpcon_voter voter, quorumkit_bpcon_proposal proposal,
                                                  uint64_t prior, const quorumkit_bpcon_report* reports, size_t count,
                                                  quorumkit_bpcon_save* save) {
  if (!save || !valid(proposal)) {
    return QUORUMKIT_BPCON_INVALID_INPUT;
  }

  lean_object* image;
  quorumkit_bpcon_action action = reopen(voter, &image);
  if (action != QUORUMKIT_BPCON_READY) {
    return action;
  }

  action = pages(voter.drawing, reports, count);
  if (action != QUORUMKIT_BPCON_READY) {
    lean_dec(image);
    return action;
  }

  lean_object* rows = lean_alloc_array(count, count);
  for (size_t i = 0; i < count; ++i) {
    const size_t size = reports[i].size - 1;
    const uint8_t* text = reports[i].text;
    lean_array_set_core(rows, i, quorumkit_lean_bpcon_page(text[size], bpcon_bytes(text, size)));
  }

  lean_object* name = bpcon_bytes(proposal.value, proposal.size);
  return stage(quorumkit_lean_bpcon_approve(image, proposal.round, name, prior, rows), save);
}

static quorumkit_bpcon_action approvals(const quorumkit_bpcon_drawing* d, const quorumkit_bpcon_approval* proof,
                                        size_t count, b_lean_obj_arg body, uint8_t* signers) {
  uint8_t text[QUORUMKIT_BPCON_MAX_VOTE_TEXT];
  const size_t size = lean_sarray_size(body);
  if (!proof || count > d->voter_count || count < 2 * (d->voter_count / 3) + 1 || size >= sizeof(text)) {
    return QUORUMKIT_BPCON_INVALID_EVIDENCE;
  }

  memcpy(text, lean_sarray_cptr(body), size);
  for (size_t i = 0; i < count; ++i) {
    const uint8_t peer = proof[i].peer;
    if (peer >= d->voter_count || (i && peer <= signers[i - 1])) {
      return QUORUMKIT_BPCON_INVALID_EVIDENCE;
    }

    text[size] = peer;
    const quorumkit_bpcon_action action = authenticate(d, peer, text, size + 1, proof[i].signature);
    if (action != QUORUMKIT_BPCON_READY) {
      return action;
    }
    signers[i] = peer;
  }
  return QUORUMKIT_BPCON_READY;
}

quorumkit_bpcon_action quorumkit_bpcon_v2_cast(quorumkit_bpcon_voter voter, quorumkit_bpcon_proposal proposal,
                                               const quorumkit_bpcon_approval* proof, size_t count,
                                               quorumkit_bpcon_save* save) {
  if (!save || !valid(proposal)) {
    return QUORUMKIT_BPCON_INVALID_INPUT;
  }

  lean_object* image;
  quorumkit_bpcon_action action = reopen(voter, &image);
  if (action != QUORUMKIT_BPCON_READY) {
    return action;
  }

  lean_object* name = bpcon_bytes(proposal.value, proposal.size);
  lean_inc(image);
  lean_inc(name);
  lean_object* body = quorumkit_lean_bpcon_body(image, proposal.round, name);

  uint8_t signers[QUORUMKIT_BPCON_MAX_VOTERS];
  action = approvals(voter.drawing, proof, count, body, signers);
  if (action != QUORUMKIT_BPCON_READY) {
    lean_dec(body);
    lean_dec(name);
    lean_dec(image);
    return action;
  }

  return stage(quorumkit_lean_bpcon_cast(image, proposal.round, name, body, bpcon_bytes(signers, count)), save);
}
