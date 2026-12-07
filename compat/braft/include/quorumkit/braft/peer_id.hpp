#ifndef QUORUMKIT_BRAFT_PEER_ID_HPP
#define QUORUMKIT_BRAFT_PEER_ID_HPP

#include <optional>
#include <string_view>

namespace quorumkit::braft {

struct ReplicaAddress {
  std::string_view endpoint;
  int index;
};

// Split a replica ID into its endpoint and index without resolving the host.
// The endpoint views the input string. A replica role can be omitted or 0.
// Keep the original ID for storage and wire messages. An endpoint used
// to dial the replica can come from a separate routing table.
[[nodiscard]] std::optional<ReplicaAddress> ParseReplicaId(std::string_view id);

}  // namespace quorumkit::braft

#endif
