#pragma once

#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>

namespace quorumkit::bytes {

// How many bytes belong to the next command? Prefix a byte string with a
// four-byte count. Use network order for every integer so a Java reader
// can read the same record with DataInputStream.
struct Writer {
  std::string data;

  void Byte(uint8_t n) { data.push_back(static_cast<char>(n)); }

  void Count(std::size_t n) {
    if (n > std::numeric_limits<int32_t>::max()) {
      throw std::length_error("Record too large");
    }

    Number<4>(n);
  }

  void Long(uint64_t n) { Number<8>(n); }

  void Bytes(std::string_view bytes) {
    Count(bytes.size());
    data.append(bytes);
  }

 private:
  // Fill from the low byte up so the most significant byte comes first
  // on every host. Grow the string once per field.
  template <std::size_t Width>
  void Number(uint64_t n) {
    char field[Width];
    for (std::size_t i = Width; i > 0; --i) {
      field[i - 1] = static_cast<char>(n & 0xff);
      n >>= 8;
    }

    data.append(field, Width);
  }
};

struct InvalidPacket : std::runtime_error {
  InvalidPacket() : std::runtime_error("Invalid packet") {}
};

struct Reader {
  std::string_view data;

  void End() const {
    if (!data.empty()) {
      throw InvalidPacket();
    }
  }

  uint8_t Byte() {
    if (data.empty()) {
      throw InvalidPacket();
    }

    const uint8_t value = data.front();
    data.remove_prefix(1);
    return value;
  }

  uint64_t Number(int width = 8) {
    uint64_t result = 0;
    for (int i = 0; i < width; ++i) {
      result = (result << 8) | Byte();
    }

    return result;
  }

  std::string Bytes(size_t limit = std::string_view::npos) {
    const auto size = Number(4);
    if (size > limit || size > data.size()) {
      throw InvalidPacket();
    }

    std::string result(data.substr(0, size));
    data.remove_prefix(size);
    return result;
  }
};

}  // namespace quorumkit::bytes
