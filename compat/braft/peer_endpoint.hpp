#ifndef QUORUMKIT_BRAFT_PEER_ENDPOINT_HPP
#define QUORUMKIT_BRAFT_PEER_ENDPOINT_HPP

#include <charconv>
#include <cstdint>
#include <string_view>

namespace quorumkit::braft::detail {

inline std::string_view EndpointPrefix(std::string_view address) {
  if (address.empty() || address.find('\0') != std::string_view::npos) {
    return {};
  }

  const auto host_end = address.front() == '[' ? address.find(']') : address.find(':');
  if (host_end == std::string_view::npos || host_end == 0) {
    return {};
  }

  const auto port_start = host_end + (address.front() == '[' ? 2 : 1);
  if (port_start >= address.size() || address[port_start - 1] != ':') {
    return {};
  }

  auto port = address.substr(port_start);
  port = port.substr(0, port.find(':'));
  uint16_t number = 0;
  const auto end = port.data() + port.size();
  const auto result = std::from_chars(port.data(), end, number);
  return result.ec == std::errc{} && result.ptr == end ? address.substr(0, port_start + port.size())
                                                       : std::string_view{};
}

// Peer identity keeps its wire spelling. Only the transport drops the index
// and the optional replica role. Witnesses have different voting semantics.
inline std::string_view PeerEndpoint(std::string_view peer) {
  const auto address = EndpointPrefix(peer);
  if (address.empty() || address.size() == peer.size()) {
    return {};
  }

  auto index = peer.substr(address.size() + 1);
  const auto role = index.find(':');
  if (role != std::string_view::npos) {
    if (index.substr(role + 1) != "0") {
      return {};
    }

    index = index.substr(0, role);
  }

  int number = 0;
  const auto end = index.data() + index.size();
  const auto result = std::from_chars(index.data(), end, number);
  return result.ec == std::errc{} && result.ptr == end ? address : std::string_view{};
}

}  // namespace quorumkit::braft::detail

#endif
