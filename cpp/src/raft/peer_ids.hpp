#ifndef QUORUMKIT_PEER_IDS_HPP
#define QUORUMKIT_PEER_IDS_HPP

#include <set>
#include <span>
#include <string>
#include <string_view>

namespace quorumkit::raft::detail {

inline bool ValidId(std::string_view id) { return !id.empty() && id.find('\0') == std::string_view::npos; }

inline bool ValidPeers(std::span<const std::string> peers) {
  std::set<std::string_view> unique;
  for (const auto& peer : peers) {
    if (!ValidId(peer) || !unique.insert(peer).second) {
      return false;
    }
  }

  return true;
}

}  // namespace quorumkit::raft::detail

#endif
