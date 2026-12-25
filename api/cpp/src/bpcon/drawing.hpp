#pragma once

#include <algorithm>
#include <cstddef>
#include <vector>

#include "quorumkit/bpcon.h"
#include "quorumkit/bpcon/verifier.hpp"

namespace quorumkit::bpcon::inline v2 {

static_assert(PublicKey{}.size() == QUORUMKIT_BPCON_KEY_BYTES);

// Copy the keys in seat order. The C view borrows the group name and
// this vector until the call returns. Keep large rosters off the stack.
class NativeDrawing {
 private:
  std::vector<quorumkit_bpcon_key> keys_;

 public:
  explicit NativeDrawing(const Drawing& drawing)
      : keys_(drawing.voters.size() <= QUORUMKIT_BPCON_MAX_VOTERS ? drawing.voters.size() : 0),
        view{reinterpret_cast<const uint8_t*>(drawing.group.data()),
             drawing.group.size(),
             drawing.configuration,
             keys_.data(),
             drawing.voters.size(),
             drawing.slot} {
    for (size_t i = 0; i < keys_.size(); ++i) {
      const auto& key = drawing.voters[i];
      std::copy(key.begin(), key.end(), keys_[i].bytes);
    }
  }

  NativeDrawing(const NativeDrawing&) = delete;
  NativeDrawing& operator=(const NativeDrawing&) = delete;

  const quorumkit_bpcon_drawing view;
};

}  // namespace quorumkit::bpcon::inline v2
