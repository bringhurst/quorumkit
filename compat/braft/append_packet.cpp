#include <algorithm>
#include <new>
#include <utility>

#include "packets.hpp"
#include "replica_state.hpp"
#include "segment_storage.hpp"

namespace quorumkit::braft {
namespace detail {

std::error_code DecodedAppend::Views(std::vector<LogEntryView>& views) const {
  try {
    std::vector<LogEntryView> decoded;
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

std::error_code EncodeAppend(const protocol::AppendRequest& request, std::string& body, std::string& attachment) {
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

std::error_code EncodeAppendReply(const protocol::AppendResponse& response, std::string& body) {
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

std::error_code DecodeAppendReply(std::string_view body, protocol::AppendResponse& response) {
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
    response.conflict_start = LogPosition{.term = static_cast<uint64_t>(packet.conflict->term),
                                          .index = static_cast<uint64_t>(packet.conflict->first_index)};
  }

  return {};
}

}  // namespace detail

std::error_code FollowerReceiver::AppendEntries(std::string_view request, std::string_view attachment,
                                                std::string& response, bool* leader_contact) {
  Status status;
  if (auto ec = GetStatus(status)) {
    return ec;
  }

  detail::DecodedAppend packet;
  if (auto ec = detail::DecodeAppend(request, attachment, packet, append_limits_)) {
    return ec;
  }

  std::vector<LogEntryView> views;
  if (auto ec = packet.Views(views)) {
    return ec;
  }

  protocol::AppendResponse reply;
  bool contact;
  if (auto ec = state_->ReceiveAppend(packet.header, views, reply, contact)) {
    return ec;
  }

  if (auto ec = detail::EncodeAppendReply(reply, response)) {
    return ec;
  }

  if (leader_contact) {
    *leader_contact = contact;
  }

  return {};
}

std::error_code FollowerReceiver::MakeAppendRequest(std::string_view peer, std::size_t max_entries,
                                                    std::size_t max_bytes, AppendCall& call) {
  const quorumkit::detail::ReplicaState::AppendLimits limits{
      .entries = std::min(max_entries, append_limits_.max_entries),
      .bytes = std::min(max_bytes, append_limits_.max_bytes),
      .voters = append_limits_.max_voters};

  quorumkit::detail::ReplicaState::AppendBatch batch;
  if (auto ec = state_->BuildAppend(peer, limits, batch)) {
    return ec;
  }

  AppendCall next{.id = batch.id, .body = {}, .attachment = {}};
  if (auto ec = detail::EncodeAppend(batch.request, next.body, next.attachment)) {
    if (auto release = state_->CompleteAppend(peer, batch.id, nullptr, nullptr)) {
      return release;
    }

    return ec;
  }

  call = std::move(next);
  return {};
}

std::error_code FollowerReceiver::FinishAppend(std::string_view peer, uint64_t call_id,
                                               std::optional<std::string_view> response, bool* contact) {
  if (!response) {
    return state_->CompleteAppend(peer, call_id, nullptr, contact);
  }

  if (contact) {
    *contact = false;
  }

  Status status;
  if (auto ec = GetStatus(status)) {
    return ec;
  }

  if (status.role != QUORUMKIT_LEADER || !state_->HasPendingAppend(peer, call_id)) {
    return {};
  }

  protocol::AppendResponse reply;
  if (auto ec = detail::DecodeAppendReply(*response, reply)) {
    if (auto release = state_->CompleteAppend(peer, call_id, nullptr, contact)) {
      return release;
    }

    return ec;
  }

  return state_->CompleteAppend(peer, call_id, &reply, contact);
}

}  // namespace quorumkit::braft
