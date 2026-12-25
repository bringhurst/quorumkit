#pragma once

#include <algorithm>
#include <cstddef>

#include "quorumkit/bpcon.h"
#include "quorumkit/bpcon/verifier.hpp"

namespace quorumkit::bpcon {

// Copy the keys in seat order. The C view borrows the group name and
// this array until the call returns. Let C reject an oversized roster.
class NativeDrawing {
 public:
  explicit NativeDrawing(const Drawing& drawing)
      : view{reinterpret_cast<const uint8_t*>(drawing.group.data()),
             drawing.group.size(),
             drawing.configuration,
             keys_,
             drawing.voters.size(),
             drawing.slot} {
    if (drawing.voters.size() <= QUORUMKIT_BPCON_MAX_VOTERS) {
      for (size_t i = 0; i < drawing.voters.size(); ++i) {
        const auto& key = drawing.voters[i];
        std::copy(key.begin(), key.end(), keys_[i].bytes);
      }
    }
  }

  NativeDrawing(const NativeDrawing&) = delete;
  NativeDrawing& operator=(const NativeDrawing&) = delete;

  const quorumkit_bpcon_drawing view;

 private:
  quorumkit_bpcon_key keys_[QUORUMKIT_BPCON_MAX_VOTERS];
};

}  // namespace quorumkit::bpcon
