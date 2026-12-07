#include "quorumkit/braft/peer_id.hpp"

#include "peer_endpoint.hpp"

namespace quorumkit::braft {

std::optional<ReplicaAddress> ParseReplicaId(std::string_view id) {
  const auto parts = detail::SplitPeerId(id);
  if (parts.endpoint.empty() || parts.role != "0") {
    return std::nullopt;
  }

  return ReplicaAddress{.endpoint = parts.endpoint, .index = parts.index};
}

}  // namespace quorumkit::braft
