#include <new>
#include <utility>

#include "entry_kind.hpp"
#include "packets.hpp"

namespace quorumkit::braft {
namespace detail {

std::error_code DecodedAppend::Views(std::vector<raft::LogEntryView>& views) const {
  try {
    std::vector<raft::LogEntryView> decoded;
    decoded.reserve(entries.size());
    for (const auto& entry : entries) {
      decoded.push_back({.term = static_cast<uint64_t>(entry.term),
                         .kind = ToEntryKind(entry.type),
                         .data = entry.data,
                         .voters = entry.peers,
                         .old_voters = entry.old_peers});
    }

    views = std::move(decoded);
    return {};
  } catch (const std::bad_alloc&) {
    return std::make_error_code(std::errc::not_enough_memory);
  }
}

std::error_code DecodeAppend(std::string_view body, std::string_view attachment, DecodedAppend& request,
                             AppendEntriesLimits limits) {
  AppendEntriesRequest packet;
  if (auto ec = DecodeAppendEntries(body, attachment, packet, limits)) {
    return ec;
  }

  request = {.header = {.route = {.group = std::move(packet.group_id),
                                  .from = std::move(packet.server_id),
                                  .to = std::move(packet.peer_id)},
                        .term = static_cast<uint64_t>(packet.term),
                        .previous = {.term = static_cast<uint64_t>(packet.prev_log_term),
                                     .index = static_cast<uint64_t>(packet.prev_log_index)},
                        .leader_commit = static_cast<uint64_t>(packet.committed_index)},
             .entries = std::move(packet.entries)};
  return {};
}

std::error_code EncodeAppend(const raft::protocol::AppendRequest& request, std::string& body, std::string& attachment) {
  const auto& header = request.header;
  AppendEntriesRequest packet{.group_id = header.route.group,
                              .server_id = header.route.from,
                              .peer_id = header.route.to,
                              .term = static_cast<int64_t>(header.term),
                              .prev_log_term = static_cast<int64_t>(header.previous.term),
                              .prev_log_index = static_cast<int64_t>(header.previous.index),
                              .committed_index = static_cast<int64_t>(header.leader_commit),
                              .entries = {}};
  packet.entries.reserve(request.entries.size());
  for (const auto& entry : request.entries) {
    packet.entries.push_back({.term = static_cast<int64_t>(entry.term),
                              .type = ToEntryType(entry.kind),
                              .data = entry.data,
                              .peers = entry.voters.peers,
                              .old_peers = entry.voters.old_peers});
  }

  return EncodeAppendEntries(packet, body, attachment);
}

std::error_code EncodeAppendReply(const raft::protocol::AppendResponse& response, std::string& body) {
  AppendEntriesResponse packet{.term = static_cast<int64_t>(response.term),
                               .success = response.success,
                               .last_log_index = {},
                               .readonly = response.read_only};
  if (response.last_index) {
    packet.last_log_index = static_cast<int64_t>(*response.last_index);
  }

  if (response.conflict_start) {
    packet.conflict = AppendConflict{.term = static_cast<int64_t>(response.conflict_start->term),
                                     .first_index = static_cast<int64_t>(response.conflict_start->index)};
  }

  return EncodeAppendResponse(packet, body);
}

std::error_code DecodeAppendReply(std::string_view body, raft::protocol::AppendResponse& response) {
  constexpr std::size_t kMaxReplyBytes = 4096;
  if (body.size() > kMaxReplyBytes) {
    return std::make_error_code(std::errc::message_size);
  }

  AppendEntriesResponse packet;
  if (auto ec = DecodeAppendResponse(body, packet)) {
    return ec;
  }

  response = {.term = static_cast<uint64_t>(packet.term),
              .success = packet.success,
              .last_index = {},
              .read_only = packet.readonly};
  if (packet.last_log_index) {
    response.last_index = static_cast<uint64_t>(*packet.last_log_index);
  }

  if (packet.conflict) {
    response.conflict_start = raft::LogPosition{.term = static_cast<uint64_t>(packet.conflict->term),
                                                .index = static_cast<uint64_t>(packet.conflict->first_index)};
  }

  return {};
}

}  // namespace detail

}  // namespace quorumkit::braft
