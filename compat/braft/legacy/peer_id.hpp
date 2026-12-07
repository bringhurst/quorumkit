#ifndef QUORUMKIT_BRAFT_LEGACY_PEER_ID_HPP
#define QUORUMKIT_BRAFT_LEGACY_PEER_ID_HPP

#include <braft/configuration.h>

#include <optional>
#include <string>
#include <string_view>

#include "../peer_endpoint.hpp"

namespace quorumkit::braft::legacy {

// The selected braft headers determine whether PeerId has a role field.
template <typename Peer>
bool DecodeRole(std::string_view role, Peer& peer) {
  if (role == "0") {
    return true;
  }

  if constexpr (requires { peer.role; }) {
    if (role == "1") {
      peer.role = static_cast<decltype(peer.role)>(1);
      return true;
    }
  }

  return false;
}

inline std::optional<::braft::PeerId> DecodePeerId(std::string_view text, bool default_index = false) {
  auto parts = detail::SplitPeerId(text);
  if (parts.endpoint.empty() && default_index && detail::EndpointPrefix(text) == text) {
    parts.endpoint = text;
  }

  butil::EndPoint endpoint;
  if (parts.endpoint.empty() || butil::str2endpoint(std::string(parts.endpoint).c_str(), &endpoint) != 0) {
    return std::nullopt;
  }

  ::braft::PeerId peer(endpoint, parts.index);
  if (!DecodeRole(parts.role, peer)) {
    return std::nullopt;
  }

  return peer;
}

}  // namespace quorumkit::braft::legacy

#endif
