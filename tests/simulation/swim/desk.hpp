// Let the C++ clock drive one Lean detector without copying its state.
#pragma once

#include <lean/lean.h>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace trial {

void Initialize();

struct Release {
  void operator()(lean_object* value) const;
};
using Object = std::unique_ptr<lean_object, Release>;

// A packet in flight owns its bytes and any suspicion origins until delivery.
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
  Desk(uint64_t node, uint64_t room, uint64_t policy);

  uint64_t Due() const;
  bool Idle() const;
  bool Eligible(uint64_t now, uint64_t peer) const;

  Effects Timeout(uint64_t now);
  Effects Receive(uint64_t now, uint64_t number, uint64_t sender, Object payload);
  Effects Probe(uint64_t now, uint64_t subject, uint64_t helper);

 private:
  Effects Apply(lean_obj_arg result);

  Object state_;
};

}  // namespace trial
