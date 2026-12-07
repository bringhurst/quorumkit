#ifndef QUORUMKIT_BRAFT_PEER_LISTS_HPP
#define QUORUMKIT_BRAFT_PEER_LISTS_HPP

#include <set>
#include <span>
#include <string>
#include <string_view>

#include "peer_endpoint.hpp"

namespace quorumkit::braft::detail {

inline bool ValidId(std::string_view id) { return !id.empty() && id.find('\0') == std::string_view::npos; }

inline bool ValidReplica(std::string_view peer) { return ValidId(peer) && SplitPeerId(peer).role == "0"; }

inline bool ValidPeers(std::span<const std::string> peers) {
  std::set<std::string_view> unique;
  for (const auto& peer : peers) {
    if (!ValidReplica(peer) || !unique.insert(peer).second) {
      return false;
    }
  }

  return true;
}

}  // namespace quorumkit::braft::detail

#endif
