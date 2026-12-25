#pragma once

#include <cstdint>
#include <string_view>

namespace quorumkit::bytes {

// Catch accidental damage during storage. The host still has to prevent
// replacement by an older, intact generation. See RFC 1950, section 2.2.
// Pass the checksum of a published prefix to extend it with one batch.
inline uint32_t Adler32(std::string_view data, uint32_t previous = 1) {
  uint32_t a = previous & 0xffff;
  uint32_t b = previous >> 16;

  for (unsigned char byte : data) {
    a = (a + byte) % 65521;
    b = (b + a) % 65521;
  }
  return (b << 16) | a;
}

}  // namespace quorumkit::bytes
