// How much did A queue for the ferry? Count one encoded snapshot per
// destination. A decoded reply can be late or negative. Only the receiver
// knows whether its application finished activating the image.
#pragma once

#include <algorithm>
#include <cstdint>

#include "quorumkit/raft/types.hpp"

namespace quorumkit::raft::peer {

// One open owner. A refusal by the rate check produces no packet. An
// unanswered call stays outstanding until the host returns its ticket.
struct Transfers {
  uint64_t encoded = 0;
  uint64_t bytes = 0;
  uint64_t peak = 0;
  uint64_t retries = 0;
  uint64_t retry_bytes = 0;
  uint64_t outstanding = 0;
  uint64_t replies = 0;
  uint64_t no_reply = 0;
  uint64_t paced = 0;
  bool saturated = false;
  LogPosition latest{};

  void Paced() noexcept { Add(paced, 1); }

  void Encoded(LogPosition cut, uint64_t size, bool retry) noexcept {
    latest = cut;
    Add(encoded, 1);
    Add(bytes, size);
    peak = std::max(peak, size);
    if (retry) {
      Add(retries, 1);
      Add(retry_bytes, size);
    }
    // A call number never wraps or repeats during this open. The number
    // of outstanding calls cannot exceed the number issued.
    ++outstanding;
  }

  void Completed(bool decoded) noexcept {
    --outstanding;
    Add(decoded ? replies : no_reply, 1);
  }

 private:
  void Add(uint64_t& count, uint64_t amount) noexcept {
    if (amount > UINT64_MAX - count) {
      saturated = true;
      count = UINT64_MAX;
    } else {
      count += amount;
    }
  }
};

}  // namespace quorumkit::raft::peer
