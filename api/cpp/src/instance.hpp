#pragma once

#include <atomic>
#include <cstdint>
#include <stdexcept>

namespace quorumkit {

// A reopened voter can start with request one again. Give each handle a
// fresh number so a late answer cannot finish the new handle's request.
inline uint64_t NewInstance() {
  static std::atomic<uint64_t> last{};
  auto current = last.load();
  do {
    if (current == UINT64_MAX) {
      throw std::overflow_error("Instance numbers exhausted");
    }
  } while (!last.compare_exchange_weak(current, current + 1));

  return current + 1;
}

}  // namespace quorumkit
