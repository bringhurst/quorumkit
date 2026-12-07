#ifndef QUORUMKIT_BRAFT_NETWORK_BYTES_HPP
#define QUORUMKIT_BRAFT_NETWORK_BYTES_HPP

#include <cstddef>
#include <string_view>

namespace quorumkit::braft::detail {

template <typename UInt>
UInt ReadNetworkOrder(std::string_view bytes) {
  UInt value = 0;
  for (char byte : bytes) {
    value = (value << 8) | static_cast<unsigned char>(byte);
  }

  return value;
}

template <typename UInt>
void WriteNetworkOrder(UInt value, char* bytes) {
  for (std::size_t i = sizeof(value); i > 0; --i) {
    bytes[i - 1] = static_cast<char>(value & 0xff);
    value >>= 8;
  }
}

}  // namespace quorumkit::braft::detail

#endif
