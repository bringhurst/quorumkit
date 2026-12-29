// Let the C++ clock drive one Lean detector without copying its state.
#pragma once

#include <lean/lean.h>

#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

// Private bridge to SwimDesk.Native. These calls consume their arguments.
// A packet in flight owns its bytes and any suspicion origins until delivery.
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

struct Release {
  void operator()(lean_object* value) const { lean_dec(value); }
};
using Object = std::unique_ptr<lean_object, Release>;

// The next Lean call consumes this reference. Keep the owner's copy.
inline Object Share(b_lean_obj_arg value) {
  lean_inc(value);
  return Object(value);
}

inline void Initialize() {
  Object result(initialize_quorumkit_SwimDesk_Native(1));
  if (lean_io_result_is_error(result.get())) {
    lean_io_result_show_error(result.get());
    throw std::runtime_error("Cannot load SWIM rules");
  }

  lean_io_mark_end_initialization();
}

struct Packet {
  uint64_t to;
  Object payload;
  std::string label;
};

struct Effects {
  std::vector<std::string> lines;
  std::vector<Packet> outgoing;
};

class Desk {
 public:
  Desk(uint64_t node, uint64_t room, uint64_t policy) : state_(Value(swim_trial_open(node, room, policy))) {}

  uint64_t Due() const { return swim_trial_due(Share(state_.get()).release()); }
  bool Idle() const { return swim_trial_idle(Share(state_.get()).release()); }

  bool Eligible(uint64_t now, uint64_t peer) const {
    return swim_trial_eligible(Share(state_.get()).release(), now, peer);
  }

  Effects Timeout(uint64_t now) { return Apply(swim_trial_timeout(state_.release(), now)); }

  Effects Receive(uint64_t now, uint64_t number, uint64_t sender, Object payload) {
    return Apply(swim_trial_receive(state_.release(), now, number, sender, payload.release()));
  }

  Effects Probe(uint64_t now, uint64_t subject, uint64_t helper) {
    return Apply(swim_trial_probe(state_.release(), now, subject, helper));
  }

 private:
  // Except.error holds the reason for refusing an event. Stop the run
  // at that event so a rejected input cannot look like a lost packet.
  static Object Value(lean_obj_arg result) {
    Object owner(result);
    auto* value = lean_ctor_get(result, 0);
    if (lean_obj_tag(result) == 0) {
      throw std::runtime_error(lean_string_cstr(value));
    }

    return Share(value);
  }

  Effects Apply(lean_obj_arg result) {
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

  Object state_;
};

}  // namespace trial
