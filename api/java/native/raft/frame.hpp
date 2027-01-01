// Can the complete turn fit in one Java array? A single legal append
// can go to many followers. Count the packet once per destination.
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <stdexcept>

#include "endpoint.hpp"

namespace quorumkit::raft::java {

// Leave the same eight bytes of headroom as the JDK's soft array limit.
inline constexpr std::size_t kMaxFrame = INT32_MAX - 8;

class FrameSize {
 public:
  constexpr bool Add(std::size_t bytes) {
    if (bytes > kMaxFrame - size_) return false;
    size_ += bytes;
    return true;
  }

  constexpr std::size_t Size() const { return size_; }

 private:
  std::size_t size_ = 0;
};

// Check the last byte and a count that would wrap an unchecked sum.
static_assert([] {
  FrameSize frame;
  return frame.Add(kMaxFrame - 1) && frame.Add(1) && !frame.Add(1) && !frame.Add(SIZE_MAX) && frame.Size() == kMaxFrame;
}());

inline std::size_t ReplyBytes(std::size_t header, std::span<const peer::Update> updates,
                              std::span<const peer::Call> requests) {
  FrameSize frame;
  const auto add = [&](std::size_t bytes) {
    if (!frame.Add(bytes)) throw std::length_error("Raft reply exceeds the Java array limit");
  };
  add(header);
  for (const auto& update : updates) {
    add(1 + 16);  // Kind, term and index. The host already decoded a restore.
    if (update.kind == peer::Update::Kind::kCommand) {
      add(4);
      add(update.data.size());
    }
  }

  add(1 + 4);  // End of the updates and number of requests.
  for (const auto& request : requests) {
    add(8 + 1 + 4 + 4);  // Ticket, kind and two byte counts.
    add(request.peer.size());
    add(request.packet.size());
  }
  return frame.Size();
}

}  // namespace quorumkit::raft::java
