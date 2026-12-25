#pragma once

#include <cstdint>
#include <cstring>

#include "quorumkit/bpcon/verifier.hpp"
#include "record_io.hpp"

namespace quorumkit::bpcon::java {

// The caller knows the drawing before it sees any evidence. Both the
// voter and the offline verifier take these fields from Java's Drawing.
inline Drawing ReadDrawing(bytes::Reader& in) {
  Drawing drawing;
  drawing.group = in.Bytes(255);
  drawing.configuration = in.Number();
  drawing.slot = in.Number();

  const auto count = in.Byte();
  if (count > 64 || count * PublicKey{}.size() > in.data.size()) {
    throw bytes::InvalidPacket();
  }

  drawing.voters.resize(count);
  for (auto& key : drawing.voters) {
    std::memcpy(key.data(), in.data.data(), key.size());
    in.data.remove_prefix(key.size());
  }
  return drawing;
}

inline int32_t Copy(const bytes::Writer& result, char* output, int64_t capacity) {
  if (result.data.size() > static_cast<size_t>(capacity)) {
    return 0;
  }

  std::memcpy(output, result.data.data(), result.data.size());
  return static_cast<int32_t>(result.data.size());
}

}  // namespace quorumkit::bpcon::java
