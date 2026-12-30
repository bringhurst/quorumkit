// Keep every Lean call, including the last release of a packet, in the
// detector library. The clock uses the host's C++ runtime.
#include "desk.hpp"

#include <stdexcept>

// Private bridge to SwimDesk.Native. These calls consume their arguments.
extern "C" {
lean_obj_res initialize_quorumkit_SwimDesk_Native(uint8_t builtin);
lean_obj_res swim_trial_open(uint64_t node, uint64_t room, uint64_t policy);
uint64_t swim_trial_due(lean_obj_arg desk);
lean_obj_res swim_trial_timeout(lean_obj_arg desk, uint64_t now);
lean_obj_res swim_trial_receive(lean_obj_arg desk, uint64_t now, uint64_t number, uint64_t sender,
                                lean_obj_arg payload);
uint8_t swim_trial_eligible(lean_obj_arg desk, uint64_t now, uint64_t peer);
lean_obj_res swim_trial_probe(lean_obj_arg desk, uint64_t now, uint64_t subject, uint64_t helper);
uint8_t swim_trial_idle(lean_obj_arg desk);
}

namespace trial {
namespace {

// The next Lean call consumes this reference. Keep the owner's copy.
Object Share(b_lean_obj_arg value) {
  lean_inc(value);
  return Object(value);
}

// Except.error holds the reason for refusing an event. Stop the run
// at that event so a rejected input cannot look like a lost packet.
Object Value(lean_obj_arg result) {
  Object owner(result);
  auto* value = lean_ctor_get(result, 0);
  if (lean_obj_tag(result) == 0) {
    throw std::runtime_error(lean_string_cstr(value));
  }

  return Share(value);
}

}  // namespace

void Release::operator()(lean_object* value) const { lean_dec(value); }

void Initialize() {
  Object result(initialize_quorumkit_SwimDesk_Native(1));
  if (lean_io_result_is_error(result.get())) {
    lean_io_result_show_error(result.get());
    throw std::runtime_error("Cannot load SWIM rules");
  }

  lean_io_mark_end_initialization();
}

Desk::Desk(uint64_t node, uint64_t room, uint64_t policy) : state_(Value(swim_trial_open(node, room, policy))) {}

uint64_t Desk::Due() const { return swim_trial_due(Share(state_.get()).release()); }
bool Desk::Idle() const { return swim_trial_idle(Share(state_.get()).release()); }

bool Desk::Eligible(uint64_t now, uint64_t peer) const {
  return swim_trial_eligible(Share(state_.get()).release(), now, peer);
}

Effects Desk::Timeout(uint64_t now) { return Apply(swim_trial_timeout(state_.release(), now)); }

Effects Desk::Receive(uint64_t now, uint64_t number, uint64_t sender, Object payload) {
  return Apply(swim_trial_receive(state_.release(), now, number, sender, payload.release()));
}

Effects Desk::Probe(uint64_t now, uint64_t subject, uint64_t helper) {
  return Apply(swim_trial_probe(state_.release(), now, subject, helper));
}

Effects Desk::Apply(lean_obj_arg result) {
  auto step = Value(result);
  state_ = Share(lean_ctor_get(step.get(), 0));

  // The step owns its text. Copy it before releasing the step.
  Effects out;
  auto* lines = lean_ctor_get(step.get(), 1);
  for (size_t i = 0; i < lean_array_size(lines); ++i) {
    out.lines.emplace_back(lean_string_cstr(lean_array_get_core(lines, i)));
  }

  // Outgoing stores the destination, payload and printable label in
  // that order. Only the payload has to outlive this step.
  auto* packets = lean_ctor_get(step.get(), 2);
  for (size_t i = 0; i < lean_array_size(packets); ++i) {
    auto* packet = lean_array_get_core(packets, i);
    out.outgoing.push_back({lean_unbox(lean_ctor_get(packet, 0)), Share(lean_ctor_get(packet, 1)),
                            lean_string_cstr(lean_ctor_get(packet, 2))});
  }

  return out;
}

}  // namespace trial
