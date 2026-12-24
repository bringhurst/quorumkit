#include "configuration_record.hpp"

#include <limits>
#include <utility>

#include "peer_lists.hpp"
#include "storage_meta.pb.h"

namespace quorumkit::braft {

std::error_code DecodeConfiguration(std::string_view bytes, raft::VoterConfiguration& voters) {
  compat::wire::ConfigurationMeta message;
  if (bytes.size() > std::numeric_limits<int>::max() ||
      !message.ParseFromArray(bytes.data(), static_cast<int>(bytes.size()))) {
    return std::make_error_code(std::errc::illegal_byte_sequence);
  }

  raft::VoterConfiguration decoded{.peers = {message.peers().begin(), message.peers().end()},
                                   .old_peers = {message.old_peers().begin(), message.old_peers().end()}};
  if (decoded.peers.empty() || !detail::ValidPeers(decoded.peers) || !detail::ValidPeers(decoded.old_peers)) {
    return std::make_error_code(std::errc::illegal_byte_sequence);
  }

  voters = std::move(decoded);
  return {};
}

std::error_code detail::EncodeConfiguration(std::span<const std::string> voters,
                                            std::span<const std::string> old_voters, std::size_t max_bytes,
                                            std::string& bytes) {
  compat::wire::ConfigurationMeta message;
  for (const auto& peer : voters) {
    message.add_peers(peer);
  }

  for (const auto& peer : old_voters) {
    message.add_old_peers(peer);
  }

  const auto size = message.ByteSizeLong();
  if (size > max_bytes || size > std::numeric_limits<int>::max()) {
    return std::make_error_code(std::errc::message_size);
  }

  if (!message.SerializeToString(&bytes)) {
    return std::make_error_code(std::errc::io_error);
  }

  return {};
}

}  // namespace quorumkit::braft
