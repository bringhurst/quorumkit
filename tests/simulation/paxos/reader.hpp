#pragma once

#include <cstdint>
#include <stdexcept>
#include <string_view>

namespace quorumkit::paxos::test {

inline void Check(bool condition, const char* problem) {
  if (!condition) {
    throw std::runtime_error(problem);
  }
}

// Can a mistake in the writer fool its own reader? Read the observer's
// copy independently. Both Paxos formats use network byte order.
class Reader {
 public:
  explicit Reader(std::string_view bytes) : bytes_(bytes) {}

  // RFC 1950, section 2.2. The first byte contributes to every partial
  // sum. The last contributes once. Weight them directly to check the
  // writer's running sums. The largest legal image fits in 64 bits here.
  static uint64_t Checksum(std::string_view data) {
    uint64_t sum = 1;
    uint64_t weighted = data.size();
    uint64_t weight = data.size();
    for (unsigned char byte : data) {
      sum += byte;
      weighted += byte * weight;
      --weight;
    }
    return (weighted % 65521) * 65536 + sum % 65521;
  }

  std::string_view Take(size_t count) {
    Check(count <= bytes_.size(), "Short Paxos record");
    const auto field = bytes_.substr(0, count);
    bytes_.remove_prefix(count);
    return field;
  }

  uint64_t Integer(size_t width) {
    uint64_t number = 0;
    for (unsigned char byte : Take(width)) {
      number = 256 * number + byte;
    }
    return number;
  }

  std::string_view Bytes() { return Take(Integer(4)); }

  bool Empty() const { return bytes_.empty(); }

 protected:
  std::string_view bytes_;
};

}  // namespace quorumkit::paxos::test
